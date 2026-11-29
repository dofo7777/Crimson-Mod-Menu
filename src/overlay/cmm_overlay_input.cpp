// cmm_overlay_input.cpp — 覆盖层输入子系统：游戏窗口子类化、IAT/XInput 输入屏蔽、剪贴板与 IME 文本输入
// cmm_overlay_input.cpp — Overlay input subsystem: game window subclassing, IAT/XInput input suppression, clipboard & IME text input
#include "cmm_overlay_input.h"
#include "cmm_close_escape_guard.h"
#include "hook/cmm_function_hooks.h"
#include "../core/cmm_log.h"
#include "../mod_discovery/cmm_registry.h"
#include "crimson_mod_menu.hpp"

#include <MinHook.h>
#include <windowsx.h>
#include <imm.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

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
        const UINT scancode = static_cast<UINT>((lParam >> 16) & 0xFF);
        realVk = MapVirtualKeyW(scancode, MAPVK_VSC_TO_VK_EX);
        if (realVk == 0) {
            realVk = MapVirtualKeyW(scancode, MAPVK_VSC_TO_VK);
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
using ClipCursorFn        = BOOL(WINAPI*)(const RECT*);
using XInputGetStateFn    = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// 保存游戏原始的 API 指针，供 Hook 透传调用
// Saved original API pointers for transparent forwarding from the hooks
GetRawInputDataFn   g_origGetRawInputData = nullptr;
GetRawInputBufferFn g_origGetRawInputBuffer = nullptr;
GetAsyncKeyStateFn  g_origGetAsyncKeyState = nullptr;
GetKeyStateFn       g_origGetKeyState = nullptr;
GetKeyboardStateFn  g_origGetKeyboardState = nullptr;
SetCursorPosFn      g_origSetCursorPos = nullptr;
ClipCursorFn        g_origClipCursor = nullptr;
XInputGetStateFn    g_origXInputGetState = nullptr;

// 菜单打开时置位：所有 Hook 在此时吞掉、清零游戏收到的输入
// Set while the menu is open: all hooks swallow/zero the input the game would receive
std::atomic<bool>         g_suppressGameInput{false};
// 所有关闭后键盘入口共享释放守卫；原始状态读取绕过本模块的游戏 IAT 屏蔽。
// All post-close keyboard paths share a release guard; physical reads bypass this module's game IAT suppression.
CloseEscapeGuard g_closeEscapeGuard;

bool ReadPhysicalEscapeDown() {
    const auto read = g_origGetAsyncKeyState ? g_origGetAsyncKeyState : &::GetAsyncKeyState;
    return (read(VK_ESCAPE) & 0x8000) != 0;
}

// 内联 XInput 钩子（拦截所有 xinput1_4 / xinput1_3 / xinput9_1_0 动态调用与 XInputGetStateEx）
// Inline XInput hooks (intercept dynamic calls to xinput1_4 / xinput1_3 / xinput9_1_0 and XInputGetStateEx)
struct XInputModuleHook {
    // 被 Hook 的 xinput 模块句柄
    // Handle of the hooked xinput module
    HMODULE mod = nullptr;
    cmm::hook::FunctionHook stateHook{};
    cmm::hook::FunctionHook stateExHook{};
    XInputGetStateFn origState = nullptr;
    XInputGetStateFn origStateEx = nullptr;
};
// 保护 g_xinputModuleHooks 的互斥锁与已安装模块列表
// Mutex guarding g_xinputModuleHooks plus the list of hooked modules
std::mutex g_xinputHookMutex;
std::vector<XInputModuleHook> g_xinputModuleHooks;

// XInputGetState 的内联 Hook：菜单打开时清零手柄状态
// Inline hook of XInputGetState: zero the gamepad state while the menu is open
DWORD WINAPI HookXInputGetStateInline(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    XInputGetStateFn orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        if (!g_xinputModuleHooks.empty()) orig = g_xinputModuleHooks[0].origState;
    }
    // 无原函数时报告设备未连接
    // Report "device not connected" when no original function exists
    if (!orig) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD res = orig(dwUserIndex, pState);
    // 成功读取后清空 Gamepad，使游戏收不到任何手柄输入
    // Zero Gamepad after a successful read so the game receives no gamepad input
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    }
    return res;
}

// XInputGetStateEx（导出序号 100）的内联 Hook，行为同 HookXInputGetStateInline
// Inline hook of XInputGetStateEx (export ordinal 100), same behavior as HookXInputGetStateInline
DWORD WINAPI HookXInputGetStateExInline(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    XInputGetStateFn orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        if (!g_xinputModuleHooks.empty()) orig = g_xinputModuleHooks[0].origStateEx;
    }
    if (!orig) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD res = orig(dwUserIndex, pState);
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    }
    return res;
}

// 枚举并钩住进程中已加载的所有 XInput DLL
// Enumerate and hook every XInput DLL already loaded in the process
void InstallXInputInlineHooks() {
    std::lock_guard<std::mutex> lock(g_xinputHookMutex);
    // 游戏可能动态加载的全部 xinput DLL 名
    // All xinput DLL names the game may load dynamically
    static constexpr const wchar_t* kXInputDlls[] = {
        L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll", L"xinputuap.dll"
    };
    for (const wchar_t* dllName : kXInputDlls) {
        HMODULE mod = GetModuleHandleW(dllName);
        // 未加载则跳过
        // Skip when not loaded
        if (!mod) continue;
        // 下面检查是否重复安装
        // Duplicate-install check below
        bool already = false;
        for (const auto& h : g_xinputModuleHooks) {
            if (h.mod == mod) { already = true; break; }
        }
        if (already) continue;

        XInputModuleHook entry{};
        entry.mod = mod;
        void* pState = reinterpret_cast<void*>(GetProcAddress(mod, "XInputGetState"));
        // XInputGetStateEx 以序号 100 导出
        // XInputGetStateEx is exported as ordinal 100
        void* pStateEx = reinterpret_cast<void*>(GetProcAddress(mod, reinterpret_cast<LPCSTR>(100)));
        std::vector<cmm::hook::FunctionHookRequest> reqs;
        if (pState) {
            reqs.push_back({ &entry.stateHook, pState, reinterpret_cast<void*>(&HookXInputGetStateInline),
                             reinterpret_cast<PVOID*>(&entry.origState) });
        }
        if (pStateEx && pStateEx != pState) {
            reqs.push_back({ &entry.stateExHook, pStateEx, reinterpret_cast<void*>(&HookXInputGetStateExInline),
                             reinterpret_cast<PVOID*>(&entry.origStateEx) });
        }
        if (!reqs.empty() && cmm::hook::InstallFunctionHooks(reqs)) {
            g_xinputModuleHooks.push_back(entry);
            cmm::LogInfo("Installed XInput inline hooks on %ls (state=%d, stateEx=%d)",
                         dllName, pState != nullptr ? 1 : 0, (pStateEx && pStateEx != pState) ? 1 : 0);
        }
    }
}

// 移除所有 XInput 内联 Hook 并清空记录
// Remove all XInput inline hooks and clear the records
void UninstallXInputInlineHooks() {
    std::lock_guard<std::mutex> lock(g_xinputHookMutex);
    std::vector<cmm::hook::FunctionHook*> toRemove;
    for (auto& h : g_xinputModuleHooks) {
        if (h.stateHook.installed) toRemove.push_back(&h.stateHook);
        if (h.stateExHook.installed) toRemove.push_back(&h.stateExHook);
    }
    if (!toRemove.empty()) cmm::hook::RemoveFunctionHooks(toRemove);
    g_xinputModuleHooks.clear();
}

// 读取真实手柄状态（绕过我们自己的 Hook，供菜单内部使用）
// Read the real gamepad state, bypassing our own hooks (for the menu itself)
DWORD ReadXInputStateBypass(DWORD userIndex, XINPUT_STATE* outState) {
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        for (const auto& h : g_xinputModuleHooks) {
            if (h.origState) return h.origState(userIndex, outState);
        }
    }
    return ::XInputGetState(userIndex, outState);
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
    if (!g_origGetRawInputData) return static_cast<UINT>(-1);
    const UINT res = g_origGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    if (res != static_cast<UINT>(-1) && uiCommand == RID_INPUT && pData)
        g_closeEscapeGuard.FilterRawPacket(pData, res, g_suppressGameInput.load(std::memory_order_acquire),
                                           GetTickCount64(), ReadPhysicalEscapeDown());
    return res;
}

// 缓冲读取保持混合鼠标、键盘和 HID 记录；关闭后只中和关闭用的 Esc 周期。
// Buffered reads preserve mixed mouse, keyboard and HID records; after closing only the closing Esc cycle is neutralized.
UINT WINAPI HookGetRawInputBuffer(PRAWINPUT pData, PUINT pcbSize, UINT cbSizeHeader) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (!g_origGetRawInputBuffer) return static_cast<UINT>(-1);
    const UINT capacity = pcbSize ? *pcbSize : 0;
    const UINT res = g_origGetRawInputBuffer(pData, pcbSize, cbSizeHeader);
    return g_closeEscapeGuard.FilterRawBuffer(pData, capacity, res, g_suppressGameInput.load(std::memory_order_acquire),
                                              GetTickCount64(), ReadPhysicalEscapeDown());
}

// 读取真实状态以消耗旧按下位，再应用菜单屏蔽和关闭键释放守卫。
// Read real state to consume the old press bit, then apply menu suppression and the closing-key release guard.
SHORT WINAPI HookGetAsyncKeyState(int vKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    // 先读全局屏蔽再读守卫；关闭发布 false 前已 Arm，不能在两者之间漏掉一次查询。
    // Read global suppression before the guard; closure arms before publishing false, leaving no query gap between the two.
    const bool suppressAll = g_suppressGameInput.load(std::memory_order_acquire);
    const SHORT state = g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
    const bool escape = vKey == VK_ESCAPE && g_closeEscapeGuard.SuppressState(GetTickCount64(), (state & 0x8000) != 0);
    if (suppressAll) return 0;
    return escape ? 0 : state;
}

// GetKeyState 的队列状态不能用于判定物理释放，必须另外读取绕过 Hook 的异步状态。
// GetKeyState reports queued state, so physical release requires a separate asynchronous read that bypasses the hook.
SHORT WINAPI HookGetKeyState(int nVirtKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return 0;
    if (nVirtKey == VK_ESCAPE && g_closeEscapeGuard.SuppressQueuedState(GetTickCount64(), ReadPhysicalEscapeDown())) return 0;
    return g_origGetKeyState ? g_origGetKeyState(nVirtKey) : ::GetKeyState(nVirtKey);
}

// 整张键盘状态表与逐键查询使用同一个隔离状态，防止绕过关闭 Esc 的屏蔽。
// The full keyboard-state table shares the per-key isolation state so it cannot bypass closing-Esc suppression.
BOOL WINAPI HookGetKeyboardState(PBYTE keys) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    const BOOL result = g_origGetKeyboardState ? g_origGetKeyboardState(keys) : ::GetKeyboardState(keys);
    if (result) g_closeEscapeGuard.FilterKeyboardState(keys, g_suppressGameInput.load(std::memory_order_acquire),
                                                       GetTickCount64(), ReadPhysicalEscapeDown());
    return result;
}

// 菜单打开时吞掉游戏对光标位置的设置并假装成功
// Swallow the game's SetCursorPos and pretend success while the menu is open
BOOL WINAPI HookSetCursorPos(int X, int Y) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return TRUE;
    return g_origSetCursorPos ? g_origSetCursorPos(X, Y) : ::SetCursorPos(X, Y);
}

// 菜单打开时阻止游戏把光标重新裁剪到游戏窗口
// Block the game from re-clipping the cursor to its window while the menu is open
BOOL WINAPI HookClipCursor(const RECT* lpRect) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire) && lpRect != nullptr) return TRUE;
    return g_origClipCursor ? g_origClipCursor(lpRect) : ::ClipCursor(lpRect);
}

// IAT 版 XInputGetState Hook：成功读取后清零手柄状态
// IAT-version XInputGetState hook: zero the gamepad state after a successful read
DWORD WINAPI HookXInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (!g_origXInputGetState) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD res = g_origXInputGetState(dwUserIndex, pState);
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    }
    return res;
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

// 单例访问
// Singleton access
OverlayInput& OverlayInput::Instance() {
    static OverlayInput s_instance;
    return s_instance;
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
    UninstallXInputInlineHooks();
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

// 把游戏窗口子类化，并安装输入屏蔽
// Subclass the game window and install input suppression
void OverlayInput::AttachToWindow(HWND gameHwnd) {
    if (!gameHwnd || !IsWindow(gameHwnd)) return;
    // 已附加到同一窗口则直接返回
    // Already attached to this window
    if (m_attachedHwnd.load(std::memory_order_acquire) == gameHwnd) return;

    // 先摘掉旧窗口
    // Detach the previous window first
    DetachFromWindow();

    LONG_PTR prev = SetWindowLongPtrW(gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc));
    if (prev != 0) {
        // 保存原 WndProc 供后续转发
        // Save the original WndProc for forwarding
        m_origWndProc = reinterpret_cast<WNDPROC>(prev);
        m_attachedHwnd.store(gameHwnd, std::memory_order_release);
        LogInfo("Attached WndProc subclass to game window 0x%p", gameHwnd);
        LogGameWindow(gameHwnd, "attach");
    } else {
        LogWarn("SetWindowLongPtrW failed for game window 0x%p (err=%lu)", gameHwnd, GetLastError());
    }

    InstallGameInputSuppression();
}

// 摘除子类并卸载输入屏蔽
// Remove the subclass and uninstall input suppression
void OverlayInput::DetachFromWindow() {
    // 先关闭菜单
    // Close the menu first
    SetMenuOpen(false);
    HWND hwnd = m_attachedHwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (hwnd && IsWindow(hwnd)) {
        // 若在窗口线程上直接卸载 TSF，否则异步投递到窗口线程安全清理
        // Detach TSF directly on the window thread, or post asynchronously to clean up safely
        if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
            TsfImeManager::Instance().DetachOnWindowThread();
        } else {
            SendMessageTimeoutW(hwnd, kMsgDetachTsf, 0, 0, SMTO_ABORTIFHUNG, 100, nullptr);
        }
    }
    if (hwnd && m_origWndProc && IsWindow(hwnd)) {
        LONG_PTR cur = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        // 仅当 WndProc 仍是我们的才恢复，避免覆盖别人后装的子类
        // Restore only if WndProc is still ours, so we don't clobber someone else's subclass
        if (cur == reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc)) {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_origWndProc));
        }
    }
    m_origWndProc = nullptr;
    UninstallGameInputSuppression();
}

// 打开/关闭菜单：同步全局屏蔽标志并处理光标与内部状态
// Open/close the menu: sync the global suppression flag and handle cursor & internal state
void OverlayInput::SetMenuOpen(bool open) {
    // 先建立关闭守卫，再发布菜单关闭和游戏输入放行，消除转换期间的泄漏窗口。
    // Arm the closing guard before publishing menu closure and releasing game input, eliminating the transition leak window.
    if (!open && m_menuOpen.load(std::memory_order_acquire))
        g_closeEscapeGuard.Arm(GetTickCount64(), ReadPhysicalEscapeDown());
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
    if (VirtualImeEnabled() && key && (GetForegroundWindow() != window || GetFocus() != window)) return;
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
    if (composing && !VirtualImeEnabled()) {
        if (key == VK_RETURN || key == VK_TAB || key == VK_SPACE || key == VK_ESCAPE) {
            const auto candidates = TsfImeManager::Instance().GetSnapshot();
            if (key != VK_ESCAPE && candidates.visible && TsfImeManager::Instance().SelectCandidateOnWindowThread(candidates.pageStart + candidates.selectedInPage)) return;
            if (HIMC imc = ImmGetContext(window)) {
                ImmNotifyIME(imc, NI_COMPOSITIONSTR, key == VK_ESCAPE ? CPS_CANCEL : CPS_COMPLETE, 0);
                ImmReleaseContext(window, imc);
            }
            return;
        }
    }
    const UINT imeKey = key == VK_TAB && composing ? VK_RETURN : key;
    if (VirtualImeEnabled() && TsfImeManager::Instance().ProcessVirtualKey(window, imeKey, shift, update, session)) return;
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
                    if (bytes > 0 && bytes < 4096) {
                        std::wstring w(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(imc, GCS_RESULTSTR, w.data(), static_cast<DWORD>(bytes));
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
                            const std::uint32_t pageEnd = std::min(static_cast<std::uint32_t>(cl->dwCount),
                                                                   pageStart + std::min(pageSize, 16u));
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

    // 系统队列可能在编辑结束后才交付虚拟按键，来源标记确保它们不会触发游戏或菜单热键。
    // The system queue may deliver virtual keys after editing ends; their source tag prevents gameplay or menu shortcuts.
    const LPARAM extra = GetMessageExtraInfo();
    const bool virtualTextKey = IsVirtualImeInput(extra) &&
        (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_CHAR);
    if (virtualTextKey && (!self.IsMenuOpen() || !self.IsTextEditing() ||
        static_cast<std::uint32_t>(static_cast<ULONG_PTR>(extra) >> 32) != self.m_editSession.load())) return 0;

    // 窗口线程内安全同步 IME 开关与候选窗位置
    // Safely sync IME state and candidate-window position on the window thread
    if (msg == kMsgVirtualKey) {
        if (self.IsTextEditing() && static_cast<unsigned>(wParam >> 32) == self.m_editSession.load())
            self.ProcessVirtualKeyOnWindowThread(hwnd, static_cast<UINT>(wParam & 0xFF),
                static_cast<wchar_t>((wParam >> 16) & 0xFFFF), (wParam & 0x100) != 0);
        return 0;
    }
    if (msg == kMsgBrowseImeCandidate) {
        if (self.IsTextEditing() && static_cast<unsigned>(lParam) == self.m_editSession.load() &&
            !TsfImeManager::Instance().BrowseCandidateOnWindowThread(static_cast<std::uint32_t>(wParam))) {
            self.ProcessVirtualKeyOnWindowThread(hwnd, (wParam >> 32) ? VK_PRIOR : VK_NEXT, 0, false);
        }
        return 0;
    }
    if (msg == kMsgImeCandidate) {
        if (self.IsTextEditing() && static_cast<unsigned>(lParam) == self.m_editSession.load()) {
            const auto candidates=TsfImeManager::Instance().GetSnapshot();
            if (!candidates.visible || wParam<candidates.pageStart || wParam-candidates.pageStart>=candidates.candidates.size()) return 0;
            if (!TsfImeManager::Instance().SelectCandidateOnWindowThread(static_cast<std::uint32_t>(wParam)) && !candidates.fromTsf) {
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
    if (msg == kMsgDetachTsf) {
        TsfImeManager::Instance().DetachOnWindowThread();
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
        // 若菜单已重新打开，则忽略尚未处理的恢复光标消息。
        // Ignore a queued cursor restoration if the menu has already reopened.
        if (self.IsMenuOpen()) return 0;
        // 恢复菜单打开前保存的光标，并通知原 WndProc 刷新光标
        // Restore the cursor saved before the menu opened, and notify the original WndProc to refresh it
        HCURSOR restore = self.m_savedCursor ? self.m_savedCursor : LoadCursorW(nullptr, IDC_ARROW);
        self.m_savedCursor = nullptr;
        ::SetCursor(restore);
        if (self.m_origWndProc) {
            CallWindowProcW(self.m_origWndProc, hwnd, WM_SETCURSOR,
                            reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
        return 0;
    }

    // 关闭用的 Esc 必须先经过守卫，即使用户把 Esc 本身配置成菜单开关键。
    // Closing Esc must reach the guard first, even when Esc itself is configured as the menu toggle.
    if (!self.IsMenuOpen() && wParam == VK_ESCAPE &&
        g_closeEscapeGuard.SuppressMessage(msg, wParam, lParam, GetTickCount64(), ReadPhysicalEscapeDown())) {
        return 0;
    }

    // 可配置开关热键随时可开关模组菜单（默认 F5）
    // The configurable toggle hotkey can open/close the mod menu at any time (default F5)
    if (!virtualTextKey && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && self.MatchesToggleKey(static_cast<UINT>(wParam))) {
        // bit 30 表示按键重复，忽略重复按下
        // bit 30 marks key auto-repeat; ignore repeats
        if ((lParam & (1LL << 30)) == 0 && !self.IsCapturingKeybind()) {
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

    // 轮盘触发键由每帧轮询识别；菜单关闭时吞掉其按键消息，避免游戏收到同一次按键。
    // The radial trigger key is detected by per-frame polling; swallow its key messages while closed so the game never sees the press.
    if (!virtualTextKey && !self.IsMenuOpen() && !self.IsCapturingKeybind() &&
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) &&
        self.MatchesRadialKey(static_cast<UINT>(wParam))) {
        return 0;
    }

    if (self.IsMenuOpen()) {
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
            // 吞掉原始输入，避免游戏收到
            // Swallow raw input so the game never sees it
            return 0;
        }
        // 文本编辑态下的 IME 消息与 VK_PROCESSKEY（0xE5）必须交由 DefWindowProcW 驱动系统输入法
        // In text-editing mode, IME messages and VK_PROCESSKEY (0xE5) must go to DefWindowProcW to drive the system IME
        if (self.IsTextEditing()) {
            if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR) && !virtualTextKey)
                self.SetActiveDevice(InputDevice::KeyboardMouse);
            LRESULT imeRes = 0;
            if (self.HandleImeMessage(hwnd, msg, wParam, lParam, &imeRes)) {
                return imeRes;
            }
            if ((msg == WM_KEYDOWN || msg == WM_KEYUP) && static_cast<UINT>(wParam) == VK_PROCESSKEY) {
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

    if (self.m_origWndProc) {
        // 未被消费的消息转发给原 WndProc
        // Forward unconsumed messages to the original WndProc
        return CallWindowProcW(self.m_origWndProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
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
        m_holdPad.store(0);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_mouseState.leftDown = false;
        m_pendingActions.clear();
        m_shortcutPressCount = 0;
        m_mouseState.clickEffect = {};
    }
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) {
        // 记录窗口消息顺序中的修饰键；渲染帧处理时不能依赖已经松开的异步状态。
        // Record modifiers in window-message order instead of depending on asynchronous state after release.
        const bool rightControl=wParam==VK_RCONTROL || (wParam==VK_CONTROL && (lParam&(1LL<<24)));
        const bool rightShift=wParam==VK_RSHIFT || (wParam==VK_SHIFT && MapVirtualKeyW((lParam>>16)&0xff,MAPVK_VSC_TO_VK_EX)==VK_RSHIFT);
        const unsigned modifier=(wParam==VK_CONTROL || wParam==VK_LCONTROL || wParam==VK_RCONTROL) ? (rightControl ? 2u : 1u) :
            (wParam==VK_SHIFT || wParam==VK_LSHIFT || wParam==VK_RSHIFT) ? (rightShift ? 8u : 4u) : 0u;
        if (msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN) m_editModifiers.fetch_or(modifier);
        else m_editModifiers.fetch_and(~modifier);
        const unsigned bit = wParam == VK_SPACE ? 1u : wParam == 'R' ? 2u : wParam == VK_RETURN ? 4u : wParam == 'F' ? 8u : wParam == VK_TAB ? 16u : wParam == VK_ESCAPE ? 32u : 0u;
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) m_holdKeys.fetch_or(bit);
        else m_holdKeys.fetch_and(~bit);
    }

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
                std::lock_guard<std::mutex> lock(m_mutex);
                m_keybindResult = { false, true, {} };
                m_capturingKeybind.store(false, std::memory_order_release);
                return true;
            }

            // 手柄绑定控件绝不接受普通键盘按键
            // The gamepad binding control never accepts ordinary keyboard keys
            if (mode == KeybindCaptureMode::GamepadOnly) {
                return true;
            }

            // Delete/Back 清除当前绑定
            // Delete/Back clears the current binding
            if (vk == VK_DELETE || vk == VK_BACK) {
                m_pendingModifierVk.store(0, std::memory_order_release);
                std::lock_guard<std::mutex> lock(m_mutex);
                m_keybindResult = { true, false, {} };
                m_capturingKeybind.store(false, std::memory_order_release);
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

            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            crimson::Binding b{};
            b.gamepad = false;
            b.code = vk;
            // 修饰键位掩码：1=Ctrl，2=Alt，4=Shift（高位置位表示按下）
            // Modifier bitmask: 1=Ctrl, 2=Alt, 4=Shift (high bit set means pressed)
            if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) b.modifiers |= 1;
            if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    b.modifiers |= 2;
            if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   b.modifiers |= 4;
            if (!AcceptsCapturedBinding(b.gamepad,b.code)) return true;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_keybindResult = { true, false, SerializeBinding(b) };
            m_capturingKeybind.store(false, std::memory_order_release);
            return true;
        }

        // 鼠标中键按下：录制为鼠标中键绑定（VK_MBUTTON = 4）
        // Middle mouse button pressed: record as middle-click binding (VK_MBUTTON = 4)
        if (msg == WM_MBUTTONDOWN && mode != KeybindCaptureMode::GamepadOnly) {
            m_pendingModifierVk.store(0, std::memory_order_release);
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            crimson::Binding b{};
            b.gamepad = false;
            b.code = VK_MBUTTON;
            if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) b.modifiers |= 1;
            if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    b.modifiers |= 2;
            if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   b.modifiers |= 4;
            if (!AcceptsCapturedBinding(b.gamepad,b.code)) return true;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_keybindResult = { true, false, SerializeBinding(b) };
            m_capturingKeybind.store(false, std::memory_order_release);
            return true;
        }

        // 鼠标侧键按下：录制为鼠标侧键 X1/X2 绑定（VK_XBUTTON1 = 5, VK_XBUTTON2 = 6）
        // Side mouse button pressed: record as side buttons X1/X2 binding (VK_XBUTTON1 = 5, VK_XBUTTON2 = 6)
        if (msg == WM_XBUTTONDOWN && mode != KeybindCaptureMode::GamepadOnly) {
            m_pendingModifierVk.store(0, std::memory_order_release);
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            const WORD btn = GET_XBUTTON_WPARAM(wParam);
            crimson::Binding b{};
            b.gamepad = false;
            b.code = (btn == XBUTTON2) ? VK_XBUTTON2 : VK_XBUTTON1;
            if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) b.modifiers |= 1;
            if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    b.modifiers |= 2;
            if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   b.modifiers |= 4;
            if (!AcceptsCapturedBinding(b.gamepad,b.code)) return true;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_keybindResult = { true, false, SerializeBinding(b) };
            m_capturingKeybind.store(false, std::memory_order_release);
            return true;
        }

        // 松开修饰键：若此时仍处于待定状态，说明玩家单独按下了该修饰键（例如单独 Shift）
        // Release modifier: if still pending, the user pressed the modifier alone (such as standalone Shift)
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            const UINT pending = m_pendingModifierVk.exchange(0, std::memory_order_acq_rel);
            if (pending != 0 && mode != KeybindCaptureMode::GamepadOnly) {
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                crimson::Binding b{};
                b.gamepad = false;
                b.code = pending;
                b.modifiers = 0;
                if (!AcceptsCapturedBinding(b.gamepad,b.code)) return true;
                std::lock_guard<std::mutex> lock(m_mutex);
                m_keybindResult = { true, false, SerializeBinding(b) };
                m_capturingKeybind.store(false, std::memory_order_release);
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
            if (wParam < 0x20 || wParam > 0x10ffff || (wParam >= 0xd800 && wParam <= 0xdfff)) return true;
            wchar_t units[2]{};
            int count = 1;
            if (wParam > 0xffff) {
                const auto scalar = wParam - 0x10000;
                units[0] = static_cast<wchar_t>(0xd800 + (scalar >> 10));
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
            const UINT vk = static_cast<UINT>(wParam);
            const bool ctrl = (m_editModifiers.load()&3u) || ((g_origGetAsyncKeyState ? g_origGetAsyncKeyState(VK_CONTROL) : ::GetAsyncKeyState(VK_CONTROL))&0x8000);
            const bool shift = (m_editModifiers.load()&12u) || ((g_origGetAsyncKeyState ? g_origGetAsyncKeyState(VK_SHIFT) : ::GetAsyncKeyState(VK_SHIFT))&0x8000);
            const bool multiline = m_textMultiline.load(std::memory_order_acquire);
            // 确认只接收首次按下，取消后不能由系统按键重复重新起计时。
            // Confirmation accepts initial presses only; key repeat cannot restart a canceled hold.
            if ((lParam & (1LL<<30)) && (vk==VK_TAB || (vk==VK_RETURN && !multiline))) return true;

            std::unique_lock<std::mutex> lock(m_mutex);
            // Ctrl 组合键处理文本编辑；Enter 统一由单行与多行分支处理。
            // Ctrl combinations handle text editing; Enter uses the shared single-line/multiline branch below.
            if (ctrl) {
                if (vk == 'A') { m_textEvents.keyEvents.push_back({ TextKeyAction::SelectAll, false }); return true; }
                if (vk == 'C') { m_textEvents.keyEvents.push_back({ TextKeyAction::Copy, false }); return true; }
                if (vk == 'X') { m_textEvents.keyEvents.push_back({ TextKeyAction::Cut, false }); return true; }
                if (vk == 'V') { m_textEvents.keyEvents.push_back({ TextKeyAction::Paste, false }); return true; }
                if (vk == 'Z') { m_textEvents.keyEvents.push_back({ shift ? TextKeyAction::Redo : TextKeyAction::Undo }); return true; }
                if (vk == 'Y') { m_textEvents.keyEvents.push_back({ TextKeyAction::Redo }); return true; }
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
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) return true;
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
            if (!isRepeat && !MatchesToggleKey(vk) && !m_editModifiers.load()) {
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
                case VK_LEFT:
                case 'A':       PushAction(OverlayAction::NavLeft); return true;
                case VK_RIGHT:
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
                case VK_F2:     if (!isRepeat) PushAction(OverlayAction::EditPath); return true;
                case 'H':       if (!isRepeat) PushAction(OverlayAction::OpenModHomepage); return true;
                case VK_SPACE:  if (!isRepeat) PushAction(OverlayAction::SaveSettings); return true;
                // 搜索快捷键：V 键或 Ctrl+F（单键无冲突，底部按键提示栏直接展示）
                // Search hotkey: V or Ctrl+F (conflict-free single key shown directly in the bottom keyguide bar)
                case 'V':       if (!isRepeat) PushAction(OverlayAction::Search); return true;
                // 对齐游戏 SubMenuMoveLeft2/Right2 (Z/C) 与 SettingViewSubMenuMoveLeft/Right (Q/E)
                // Aligned with the game's SubMenuMoveLeft2/Right2 (Z/C) and SettingViewSubMenuMoveLeft/Right (Q/E)
                case 'Q':
                case 'Z':
                case VK_PRIOR:  if (!isRepeat) PushAction(OverlayAction::PrevTab); return true;
                case 'E':
                case 'C':
                case VK_NEXT:   if (!isRepeat) PushAction(OverlayAction::NextTab); return true;
                // 对齐游戏 SettingViewUiCommonY：键盘为 R（手柄为 Y）
                // Aligned with the game's SettingViewUiCommonY: R on keyboard (Y on gamepad)
                case 'R':       if (!isRepeat) PushAction(OverlayAction::ResetDefault); return true;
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

// 每帧轮询手柄：菜单内把输入翻译成菜单动作，菜单外只响应开关组合键
// Poll the gamepad every frame: translate input into menu actions while the menu is open, only watch the toggle combo while closed
void OverlayInput::UpdateGamepad() {
    if (m_virtualGamepadActive) return;
    if (m_menuOpen.load(std::memory_order_acquire)) {
        // 菜单打开时确保 XInput 内联 Hook 在位
        // Ensure the XInput inline hooks are in place while the menu is open
        InstallXInputInlineHooks();
    }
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

    ProcessGamepadState(state);
}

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

            // 150ms 防抖窗口，等待组合键稳定
            // 150ms debounce window, waiting for the combo to settle
            if (now - m_captureStartTick >= 150) {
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
    // [GameHTML] settingsview.html:217-224、subsettingsview.html:128-130：X 选择，A 与空格同为应用；Start 保留为保存别名。
    // [GameHTML] settingsview.html:217-224, subsettingsview.html:128-130: X selects, A applies like Space; Start remains a save alias.
    if (pressed & XINPUT_GAMEPAD_X)             PushAction(OverlayAction::Activate);
    if (pressed & XINPUT_GAMEPAD_Y)              PushAction(OverlayAction::ResetDefault);
    if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START)) PushAction(OverlayAction::SaveSettings);
    // 右摇杆按下（RS / R3）打开设置搜索
    // Right stick click (RS / R3) opens settings search
    if (pressed & XINPUT_GAMEPAD_RIGHT_THUMB)    PushAction(OverlayAction::Search);
    if (pressed & XINPUT_GAMEPAD_LEFT_THUMB)     PushAction(OverlayAction::OpenModHomepage);
    // 对齐游戏 SubMenuMoveLeft2/Right2 (LT/RT) 并兼容 LB/RB
    // Aligned with the game's SubMenuMoveLeft2/Right2 (LT/RT), with LB/RB as fallback
    // 扳机上升沿（阈值 120）
    // Trigger rising edge (threshold 120)
    const bool ltPressed = (state.Gamepad.bLeftTrigger > 120) && (m_prevLeftTrigger <= 120);
    const bool rtPressed = (state.Gamepad.bRightTrigger > 120) && (m_prevRightTrigger <= 120);
    if (ltPressed || (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER))  PushAction(OverlayAction::PrevTab);
    if (rtPressed || (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER)) PushAction(OverlayAction::NextTab);

    // 摇杆死区（XInput 摇杆范围为 ±32768）
    // Stick deadzone (XInput stick range is ±32768)
    constexpr short kDeadzone = 12000;
    int dir = 0;
    if ((buttons & XINPUT_GAMEPAD_DPAD_UP) || state.Gamepad.sThumbLY > kDeadzone)        dir = 1;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_DOWN) || state.Gamepad.sThumbLY < -kDeadzone) dir = 2;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_LEFT) || state.Gamepad.sThumbLX < -kDeadzone) dir = 3;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_RIGHT) || state.Gamepad.sThumbLX > kDeadzone) dir = 4;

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
    const ULONGLONG now = GetTickCount64();
    g_closeEscapeGuard.ObservePhysical(now, ReadPhysicalEscapeDown());
    HWND attached = m_attachedHwnd.load(std::memory_order_acquire);
    HWND fg = GetForegroundWindow();
    const bool fgMatches = (!attached && fg != nullptr) || (attached && fg == attached);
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

    // 录制快捷键期间不响应开关热键
    // Ignore the toggle hotkey while capturing a keybind
    if (!m_capturingKeybind.load(std::memory_order_acquire)) {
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
