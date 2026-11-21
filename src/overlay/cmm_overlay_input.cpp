#include "cmm_overlay_input.h"
#include "hook/cmm_function_hooks.h"
#include "../core/cmm_log.h"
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

constexpr UINT kMsgSyncImeState  = WM_APP + 0x431;
constexpr UINT kMsgSyncImePos    = WM_APP + 0x432;
constexpr UINT kMsgRestoreCursor = WM_APP + 0x433;

std::string WideToUtf8Slice(const wchar_t* w, int chars) {
    if (!w || chars <= 0) return {};
    const int m = WideCharToMultiByte(CP_UTF8, 0, w, chars, nullptr, 0, nullptr, nullptr);
    if (m <= 0) return {};
    std::string out(static_cast<std::size_t>(m), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, chars, out.data(), m, nullptr, nullptr);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

std::string WideCharToUtf8(wchar_t ch) {
    if (ch == 0) return {};
    return WideToUtf8Slice(&ch, 1);
}

bool IsModifierVk(UINT vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_LWIN || vk == VK_RWIN;
}

std::string SerializeBinding(const crimson::Binding& b) {
    if (b.gamepad) {
        return "Pad:" + std::to_string(b.code);
    }
    return "Key:" + std::to_string(b.modifiers) + "+" + std::to_string(b.code);
}

// ===== 游戏 EXE IAT 输入屏蔽（只改写主模块自身导入槽） =====
using GetRawInputDataFn   = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using GetAsyncKeyStateFn  = SHORT(WINAPI*)(int);
using GetKeyStateFn       = SHORT(WINAPI*)(int);
using SetCursorPosFn      = BOOL(WINAPI*)(int, int);
using ClipCursorFn        = BOOL(WINAPI*)(const RECT*);
using XInputGetStateFn    = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

GetRawInputDataFn   g_origGetRawInputData = nullptr;
GetRawInputBufferFn g_origGetRawInputBuffer = nullptr;
GetAsyncKeyStateFn  g_origGetAsyncKeyState = nullptr;
GetKeyStateFn       g_origGetKeyState = nullptr;
SetCursorPosFn      g_origSetCursorPos = nullptr;
ClipCursorFn        g_origClipCursor = nullptr;
XInputGetStateFn    g_origXInputGetState = nullptr;

std::atomic<bool>         g_suppressGameInput{false};

// 内联 XInput 钩子（拦截所有 xinput1_4 / xinput1_3 / xinput9_1_0 动态调用与 XInputGetStateEx）
struct XInputModuleHook {
    HMODULE mod = nullptr;
    cmm::hook::FunctionHook stateHook{};
    cmm::hook::FunctionHook stateExHook{};
    XInputGetStateFn origState = nullptr;
    XInputGetStateFn origStateEx = nullptr;
};
std::mutex g_xinputHookMutex;
std::vector<XInputModuleHook> g_xinputModuleHooks;

DWORD WINAPI HookXInputGetStateInline(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    XInputGetStateFn orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        if (!g_xinputModuleHooks.empty()) orig = g_xinputModuleHooks[0].origState;
    }
    if (!orig) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD res = orig(dwUserIndex, pState);
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    }
    return res;
}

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

void InstallXInputInlineHooks() {
    std::lock_guard<std::mutex> lock(g_xinputHookMutex);
    static constexpr const wchar_t* kXInputDlls[] = {
        L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll", L"xinputuap.dll"
    };
    for (const wchar_t* dllName : kXInputDlls) {
        HMODULE mod = GetModuleHandleW(dllName);
        if (!mod) continue;
        bool already = false;
        for (const auto& h : g_xinputModuleHooks) {
            if (h.mod == mod) { already = true; break; }
        }
        if (already) continue;

        XInputModuleHook entry{};
        entry.mod = mod;
        void* pState = reinterpret_cast<void*>(GetProcAddress(mod, "XInputGetState"));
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

DWORD ReadXInputStateBypass(DWORD userIndex, XINPUT_STATE* outState) {
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        for (const auto& h : g_xinputModuleHooks) {
            if (h.origState) return h.origState(userIndex, outState);
        }
    }
    return ::XInputGetState(userIndex, outState);
}

struct IatPatchSlot {
    void** slot = nullptr;
    void*  hook = nullptr;
    void*  original = nullptr;
};

std::mutex                g_iatMutex;
std::vector<IatPatchSlot> g_iatSlots;

UINT WINAPI HookGetRawInputData(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (!g_origGetRawInputData) return static_cast<UINT>(-1);
    const UINT res = g_origGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    if (res != static_cast<UINT>(-1) && uiCommand == RID_INPUT && pData &&
        res >= sizeof(RAWINPUTHEADER) && g_suppressGameInput.load(std::memory_order_acquire)) {
        auto* raw = static_cast<RAWINPUT*>(pData);
        if (raw->header.dwType == RIM_TYPEMOUSE) {
            raw->data.mouse.lLastX = 0;
            raw->data.mouse.lLastY = 0;
            raw->data.mouse.usButtonFlags = 0;
            raw->data.mouse.usButtonData = 0;
        } else if (raw->header.dwType == RIM_TYPEKEYBOARD) {
            raw->data.keyboard.VKey = 0;
            raw->data.keyboard.MakeCode = 0;
            raw->data.keyboard.Message = 0;
        } else if (raw->header.dwType == RIM_TYPEHID && res > sizeof(RAWINPUTHEADER)) {
            std::memset(raw->data.hid.bRawData, 0, res - offsetof(RAWINPUT, data.hid.bRawData));
        }
    }
    return res;
}

UINT WINAPI HookGetRawInputBuffer(PRAWINPUT pData, PUINT pcbSize, UINT cbSizeHeader) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (!g_origGetRawInputBuffer) return static_cast<UINT>(-1);
    const UINT res = g_origGetRawInputBuffer(pData, pcbSize, cbSizeHeader);
    if (res != static_cast<UINT>(-1) && res > 0 && pData && g_suppressGameInput.load(std::memory_order_acquire)) {
        return 0;
    }
    return res;
}

SHORT WINAPI HookGetAsyncKeyState(int vKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return 0;
    return g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
}

SHORT WINAPI HookGetKeyState(int nVirtKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return 0;
    return g_origGetKeyState ? g_origGetKeyState(nVirtKey) : ::GetKeyState(nVirtKey);
}

BOOL WINAPI HookSetCursorPos(int X, int Y) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return TRUE;
    return g_origSetCursorPos ? g_origSetCursorPos(X, Y) : ::SetCursorPos(X, Y);
}

BOOL WINAPI HookClipCursor(const RECT* lpRect) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (g_suppressGameInput.load(std::memory_order_acquire) && lpRect != nullptr) return TRUE;
    return g_origClipCursor ? g_origClipCursor(lpRect) : ::ClipCursor(lpRect);
}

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
bool PatchIatSlot(void** slot, void* hook, void* original) {
    if (!slot || !hook || !original) return false;
    for (const auto& existing : g_iatSlots) {
        if (existing.slot == slot) return true;
    }
    std::atomic_ref<void*> importSlot(slot[0]);
    if (importSlot.load(std::memory_order_acquire) == hook) return true;
    if (importSlot.load(std::memory_order_acquire) != original) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    if (importSlot.load(std::memory_order_acquire) != original) {
        DWORD ignored = 0;
        VirtualProtect(slot, sizeof(void*), oldProt, &ignored);
        return false;
    }
    importSlot.store(hook, std::memory_order_release);
    DWORD ignored = 0;
    if (!VirtualProtect(slot, sizeof(void*), oldProt, &ignored)) {
        importSlot.store(original, std::memory_order_release);
        VirtualProtect(slot, sizeof(void*), oldProt, &ignored);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
    g_iatSlots.push_back({ slot, hook, original });
    return true;
}

} // namespace

OverlayInput& OverlayInput::Instance() {
    static OverlayInput s_instance;
    return s_instance;
}

std::string OverlayInput::ReadClipboardUtf8(HWND owner) {
    if (!OpenClipboard(owner)) return {};
    std::string out;
    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(hData))) {
            out = WideToUtf8Slice(w, static_cast<int>(wcslen(w)));
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

void OverlayInput::WriteClipboardUtf8(HWND owner, const std::string& utf8) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    if (!utf8.empty()) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
        if (n > 0) {
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(n + 1) * sizeof(wchar_t));
            if (hMem) {
                if (auto* dst = static_cast<wchar_t*>(GlobalLock(hMem))) {
                    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), dst, n);
                    dst[n] = L'\0';
                    GlobalUnlock(hMem);
                    SetClipboardData(CF_UNICODETEXT, hMem);
                } else {
                    GlobalFree(hMem);
                }
            }
        }
    }
    CloseClipboard();
}

void OverlayInput::InstallGameInputSuppression() {
    std::lock_guard<std::mutex> lock(g_iatMutex);
    if (!g_iatSlots.empty()) return;

    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    auto* base = reinterpret_cast<std::uint8_t*>(exe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return;
    const std::size_t ntOffset = static_cast<std::size_t>(dos->e_lfanew);
    if (ntOffset > 16u * 1024u * 1024u) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + ntOffset);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return;
    const std::size_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (imageSize < ntOffset + sizeof(*nt)) return;

    const auto rangeInsideImage = [imageSize](std::size_t offset, std::size_t length) {
        return offset <= imageSize && length <= imageSize - offset;
    };
    const auto rvaInsideImage = [&](std::uint64_t rva, std::size_t length) {
        return rva <= std::numeric_limits<std::size_t>::max() &&
            rangeInsideImage(static_cast<std::size_t>(rva), length);
    };
    const auto boundedCString = [&](std::uint64_t rva) -> const char* {
        if (!rvaInsideImage(rva, 1)) return nullptr;
        const std::size_t offset = static_cast<std::size_t>(rva);
        const char* text = reinterpret_cast<const char*>(base + offset);
        return std::memchr(text, '\0', imageSize - offset) ? text : nullptr;
    };

    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
        !rvaInsideImage(dir.VirtualAddress, dir.Size)) {
        return;
    }

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    const std::size_t descriptorCount = dir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (std::size_t descriptorIndex = 0; descriptorIndex < descriptorCount; ++descriptorIndex, ++desc) {
        if (desc->Name == 0) break;
        const char* importedModuleName = boundedCString(desc->Name);
        if (!importedModuleName || !desc->OriginalFirstThunk || !desc->FirstThunk ||
            !rvaInsideImage(desc->OriginalFirstThunk, sizeof(IMAGE_THUNK_DATA64)) ||
            !rvaInsideImage(desc->FirstThunk, sizeof(IMAGE_THUNK_DATA64))) {
            continue;
        }
        const std::size_t nameOffset = desc->OriginalFirstThunk;
        const std::size_t importOffset = desc->FirstThunk;
        const std::size_t maximumThunks = std::min(
            (imageSize - nameOffset) / sizeof(IMAGE_THUNK_DATA64),
            (imageSize - importOffset) / sizeof(IMAGE_THUNK_DATA64));
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + nameOffset);
        auto* imports = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + importOffset);
        for (std::size_t thunkIndex = 0; thunkIndex < maximumThunks; ++thunkIndex, ++names, ++imports) {
            if (names->u1.AddressOfData == 0) break;
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const std::uint64_t nameRva = names->u1.AddressOfData;
            if (!rvaInsideImage(nameRva, sizeof(WORD) + 1)) continue;
            const char* fnName = boundedCString(nameRva + offsetof(IMAGE_IMPORT_BY_NAME, Name));
            if (!fnName) continue;
            auto** slot = reinterpret_cast<void**>(&imports->u1.Function);

            if (std::strcmp(fnName, "GetRawInputData") == 0) {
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
    InstallXInputInlineHooks();
    LogInfo("Installed game EXE IAT input suppression (%zu slots)", g_iatSlots.size());
}

void OverlayInput::UninstallGameInputSuppression() {
    g_suppressGameInput.store(false, std::memory_order_release);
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
            remaining.push_back(s);
            continue;
        }
        DWORD oldProt = 0;
        if (!VirtualProtect(s.slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            remaining.push_back(s);
            continue;
        }
        importSlot.store(s.original, std::memory_order_release);
        DWORD ignored = 0;
        VirtualProtect(s.slot, sizeof(void*), oldProt, &ignored);
        FlushInstructionCache(GetCurrentProcess(), s.slot, sizeof(void*));
    }
    g_iatSlots.swap(remaining);
}

void OverlayInput::AttachToWindow(HWND gameHwnd) {
    if (!gameHwnd || !IsWindow(gameHwnd)) return;
    if (m_attachedHwnd.load(std::memory_order_acquire) == gameHwnd) return;

    DetachFromWindow();

    LONG_PTR prev = SetWindowLongPtrW(gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc));
    if (prev != 0) {
        m_origWndProc = reinterpret_cast<WNDPROC>(prev);
        m_attachedHwnd.store(gameHwnd, std::memory_order_release);
        LogInfo("Attached WndProc subclass to game window 0x%p", gameHwnd);
        LogGameWindow(gameHwnd, "attach");
    } else {
        LogWarn("SetWindowLongPtrW failed for game window 0x%p (err=%lu)", gameHwnd, GetLastError());
    }

    InstallGameInputSuppression();
}

void OverlayInput::DetachFromWindow() {
    SetMenuOpen(false);
    HWND hwnd = m_attachedHwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (hwnd && m_origWndProc && IsWindow(hwnd)) {
        LONG_PTR cur = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        if (cur == reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc)) {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_origWndProc));
        }
    }
    m_origWndProc = nullptr;
    UninstallGameInputSuppression();
}

void OverlayInput::SetMenuOpen(bool open) {
    const bool prev = m_menuOpen.exchange(open, std::memory_order_acq_rel);
    g_suppressGameInput.store(open, std::memory_order_release);

    if (open && !prev) {
        Reset();
        ::ClipCursor(nullptr);
        SetCursor(nullptr);
    } else if (!open && prev) {
        SetTextEditing(false, false);
        m_capturingKeybind.store(false, std::memory_order_release);
        Reset();
        if (HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire); hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgRestoreCursor, 0, 0);
        }
    }
}

void OverlayInput::Reset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pendingActions.clear();
    m_mouseState.leftClicked = false;
    m_mouseState.leftReleased = false;
    m_mouseState.rightClicked = false;
    m_mouseState.moved = false;
    m_mouseState.wheelDelta = 0.0f;
    m_textEvents = {};
    m_keybindResult = {};
    m_lastNavDir = 0;
    m_navHoldStartTick = 0;
    m_lastNavRepeatTick = 0;
}

void OverlayInput::PushAction(OverlayAction action) {
    if (action == OverlayAction::None) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pendingActions.size() < 32u) {
        m_pendingActions.push_back(action);
    }
}

std::vector<OverlayAction> OverlayInput::ConsumePendingActions() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<OverlayAction> out;
    out.swap(m_pendingActions);
    return out;
}

OverlayAction OverlayInput::ConsumePendingAction() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pendingActions.empty()) return OverlayAction::None;
    const OverlayAction first = m_pendingActions.front();
    m_pendingActions.erase(m_pendingActions.begin());
    return first;
}

MouseState OverlayInput::GetMouseStateAndClearEvents() {
    std::lock_guard<std::mutex> lock(m_mutex);
    MouseState copy = m_mouseState;
    m_mouseState.moved = false;
    m_mouseState.leftClicked = false;
    m_mouseState.leftReleased = false;
    m_mouseState.rightClicked = false;
    m_mouseState.wheelDelta = 0.0f;
    return copy;
}

void OverlayInput::SetTextEditing(bool editing, bool multiline) {
    const bool prev = m_textEditing.exchange(editing, std::memory_order_acq_rel);
    m_textMultiline.store(multiline, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_textEvents = {};
        m_imeComp.clear();
        m_imeCursorPos = -1;
        m_imeActive = false;
        m_imePendingCommit.clear();
    }
    // 关键崩溃修复：绝不在 Present 渲染线程跨线程调用 ImmGetContext / ImmAssociateContext！
    // 统一通过 PostMessageW 交由游戏窗口所属线程在 SubclassWndProc 内安全同步 IME 状态。
    if (editing != prev) {
        HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgSyncImeState, editing ? 1 : 0, 0);
        }
    }
}

void OverlayInput::SetImeCaretClientPos(int clientX, int clientY, int lineHeight) {
    const int prevX = m_imeCaretX.exchange(clientX, std::memory_order_relaxed);
    const int prevY = m_imeCaretY.exchange(clientY, std::memory_order_relaxed);
    m_imeLineH.store(std::max(16, lineHeight), std::memory_order_relaxed);
    if (m_textEditing.load(std::memory_order_acquire) &&
        (std::abs(prevX - clientX) > 2 || std::abs(prevY - clientY) > 2)) {
        m_imePosDirty.store(true, std::memory_order_release);
        HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgSyncImePos, 0, 0);
        }
    }
}

void OverlayInput::SyncImeOnWindowThread(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    // 仅在窗口所属线程调用 IMM32；不自行 ImmCreateContext/ImmAssociateContext 破坏游戏原有上下文
    HIMC imc = ImmGetContext(hwnd);
    if (!imc) return;
    const bool open = m_textEditing.load(std::memory_order_acquire);
    if (!open) {
        ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    }
    ImmSetOpenStatus(imc, open ? TRUE : FALSE);
    if (open) {
        UpdateImeCandidatePositionOnWindowThread(hwnd);
    }
    ImmReleaseContext(hwnd, imc);
}

void OverlayInput::UpdateImeCandidatePositionOnWindowThread(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    HIMC imc = ImmGetContext(hwnd);
    if (!imc) return;
    const int x = m_imeCaretX.load(std::memory_order_relaxed);
    const int y = m_imeCaretY.load(std::memory_order_relaxed);
    const int h = m_imeLineH.load(std::memory_order_relaxed);

    COMPOSITIONFORM cf{};
    cf.dwStyle = CFS_POINT;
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
}

bool OverlayInput::HandleImeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult) {
    if (!m_textEditing.load(std::memory_order_acquire)) return false;
    switch (msg) {
        case WM_IME_SETCONTEXT: {
            // 隐藏系统默认组合浮窗（我们自己在输入框内渲染带下划线的组合串），但保留候选词列表窗
            const LPARAM filtered = lParam & ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            if (outResult) *outResult = DefWindowProcW(hwnd, msg, wParam, filtered);
            return true;
        }
        case WM_IME_STARTCOMPOSITION: {
            UpdateImeCandidatePositionOnWindowThread(hwnd);
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_COMPOSITION: {
            UpdateImeCandidatePositionOnWindowThread(hwnd);
            HIMC imc = ImmGetContext(hwnd);
            if (imc) {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (lParam & GCS_CURSORPOS) {
                    const LONG pos = ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0);
                    m_imeCursorPos = (pos >= 0) ? static_cast<int>(pos) : -1;
                }
                if (lParam & GCS_COMPSTR) {
                    const LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0 && bytes < 4096) {
                        std::wstring w(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(imc, GCS_COMPSTR, w.data(), static_cast<DWORD>(bytes));
                        m_imeComp = WideToUtf8Slice(w.data(), static_cast<int>(w.size()));
                    } else {
                        m_imeComp.clear();
                    }
                    m_imeActive = !m_imeComp.empty();
                }
                if (lParam & GCS_RESULTSTR) {
                    const LONG bytes = ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
                    if (bytes > 0 && bytes < 4096) {
                        std::wstring w(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(imc, GCS_RESULTSTR, w.data(), static_cast<DWORD>(bytes));
                        m_imePendingCommit += WideToUtf8Slice(w.data(), static_cast<int>(w.size()));
                    }
                    m_imeComp.clear();
                    m_imeActive = false;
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
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_NOTIFY: {
            if (outResult) *outResult = DefWindowProcW(hwnd, msg, wParam, lParam);
            return true;
        }
        default:
            return false;
    }
}

OverlayInput::TextEditEvents OverlayInput::ConsumeTextEditEvents() {
    std::lock_guard<std::mutex> lock(m_mutex);
    TextEditEvents out = std::move(m_textEvents);
    m_textEvents = {};
    out.imeComposition = m_imeComp;
    out.imeCursorPos = m_imeCursorPos;
    out.imeActive = m_imeActive;
    if (!m_imePendingCommit.empty()) {
        out.imeCommitted = m_imePendingCommit;
        m_imePendingCommit.clear();
    }
    return out;
}

void OverlayInput::StartKeybindCapture(KeybindCaptureMode mode) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_keybindResult = {};
    m_capturePadPeakMask = 0;
    m_captureStartTick = GetTickCount64();
    m_captureMode.store(mode, std::memory_order_release);
    m_capturingKeybind.store(true, std::memory_order_release);
}

void OverlayInput::CancelKeybindCapture() {
    m_capturingKeybind.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_capturePadPeakMask = 0;
}

KeybindCaptureResult OverlayInput::ConsumeKeybindCaptureResult() {
    std::lock_guard<std::mutex> lock(m_mutex);
    KeybindCaptureResult out = std::move(m_keybindResult);
    m_keybindResult = {};
    return out;
}

LRESULT CALLBACK OverlayInput::SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    auto& self = OverlayInput::Instance();

    // 窗口线程内安全同步 IME 开关与候选窗位置
    if (msg == kMsgSyncImeState) {
        self.SyncImeOnWindowThread(hwnd);
        return 0;
    }
    if (msg == kMsgSyncImePos) {
        if (self.m_imePosDirty.load(std::memory_order_acquire)) {
            self.UpdateImeCandidatePositionOnWindowThread(hwnd);
        }
        return 0;
    }

    if (msg == kMsgRestoreCursor) {
        HCURSOR restore = self.m_savedCursor ? self.m_savedCursor : LoadCursorW(nullptr, IDC_ARROW);
        self.m_savedCursor = nullptr;
        ::SetCursor(restore);
        if (self.m_origWndProc) {
            CallWindowProcW(self.m_origWndProc, hwnd, WM_SETCURSOR,
                            reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
        return 0;
    }

    // 可配置开关热键随时可开关模组菜单（默认 F5）
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && self.MatchesToggleKey(static_cast<UINT>(wParam))) {
        if ((lParam & (1LL << 30)) == 0 && !self.IsCapturingKeybind()) {
            self.SetActiveDevice(InputDevice::KeyboardMouse);
            self.PushAction(OverlayAction::ToggleOpen);
            return 0;
        }
    }

    if (self.IsMenuOpen()) {
        if (msg == WM_SETCURSOR) {
            if (!self.m_savedCursor) {
                self.m_savedCursor = ::GetCursor();
            }
            ::SetCursor(nullptr);
            return TRUE;
        }
        if (msg == WM_INPUT) {
            return 0;
        }
        // 文本编辑态下的 IME 消息与 VK_PROCESSKEY（0xE5）必须交由 DefWindowProcW 驱动系统输入法
        if (self.IsTextEditing()) {
            LRESULT imeRes = 0;
            if (self.HandleImeMessage(hwnd, msg, wParam, lParam, &imeRes)) {
                return imeRes;
            }
            if ((msg == WM_KEYDOWN || msg == WM_KEYUP) && static_cast<UINT>(wParam) == VK_PROCESSKEY) {
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
        }
        if (self.HandleWin32Message(hwnd, msg, wParam, lParam)) {
            return 0;
        }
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
        return CallWindowProcW(self.m_origWndProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool OverlayInput::HandleWin32Message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)hwnd;

    // 1. 快捷键录制模式（键盘与手柄严格互斥）
    if (m_capturingKeybind.load(std::memory_order_acquire)) {
        const KeybindCaptureMode mode = m_captureMode.load(std::memory_order_acquire);
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const UINT vk = static_cast<UINT>(wParam);
            if (IsModifierVk(vk)) return true;

            if (vk == VK_ESCAPE) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_keybindResult = { false, true, {} };
                m_capturingKeybind.store(false, std::memory_order_release);
                return true;
            }
            if (vk == VK_DELETE || vk == VK_BACK) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_keybindResult = { true, false, {} };
                m_capturingKeybind.store(false, std::memory_order_release);
                return true;
            }
            // 手柄绑定控件绝不接受键盘按键
            if (mode == KeybindCaptureMode::GamepadOnly) {
                return true;
            }

            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            crimson::Binding b{};
            b.gamepad = false;
            b.code = vk;
            if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) b.modifiers |= 1;
            if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    b.modifiers |= 2;
            if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   b.modifiers |= 4;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_keybindResult = { true, false, SerializeBinding(b) };
            m_capturingKeybind.store(false, std::memory_order_release);
            return true;
        }
        if (msg == WM_RBUTTONDOWN) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_keybindResult = { false, true, {} };
            m_capturingKeybind.store(false, std::memory_order_release);
            return true;
        }
        return msg == WM_KEYUP || msg == WM_SYSKEYUP || msg == WM_CHAR || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP;
    }

    // 2. 文本行内编辑模式（单行 / 多行 + 完整光标/剪贴板/防双重退格）
    if (m_textEditing.load(std::memory_order_acquire)) {
        if (msg == WM_CHAR) {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            // 控制字符由 WM_KEYDOWN 统一处理，避免 Backspace/Enter 双重触发
            if (ch >= 0x20 && ch != 0x7F) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_textEvents.appendedUtf8 += WideCharToUtf8(ch);
            }
            return true;
        }
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const UINT vk = static_cast<UINT>(wParam);
            const bool ctrl = (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool multiline = m_textMultiline.load(std::memory_order_acquire);

            std::lock_guard<std::mutex> lock(m_mutex);
            if (ctrl) {
                if (vk == 'A') { m_textEvents.keyEvents.push_back({ TextKeyAction::SelectAll, false }); return true; }
                if (vk == 'C') { m_textEvents.keyEvents.push_back({ TextKeyAction::Copy, false }); return true; }
                if (vk == 'X') { m_textEvents.keyEvents.push_back({ TextKeyAction::Cut, false }); return true; }
                if (vk == 'V') { m_textEvents.keyEvents.push_back({ TextKeyAction::Paste, false }); return true; }
                if (vk == VK_RETURN) {
                    m_textEvents.confirm = true;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Confirm, false });
                    return true;
                }
            }
            switch (vk) {
                case VK_RETURN:
                    if (shift || multiline) {
                        m_textEvents.keyEvents.push_back({ TextKeyAction::InsertNewline, shift });
                    } else {
                        m_textEvents.confirm = true;
                        m_textEvents.keyEvents.push_back({ TextKeyAction::Confirm, false });
                    }
                    return true;
                case VK_ESCAPE:
                    m_textEvents.cancel = true;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Cancel, false });
                    return true;
                case VK_BACK:
                    ++m_textEvents.backspaceCount;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Backspace, shift });
                    return true;
                case VK_DELETE:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Delete, shift });
                    return true;
                case VK_LEFT:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveLeft, shift });
                    return true;
                case VK_RIGHT:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveRight, shift });
                    return true;
                case VK_UP:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveUp, shift });
                    return true;
                case VK_DOWN:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveDown, shift });
                    return true;
                case VK_HOME:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Home, shift });
                    return true;
                case VK_END:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::End, shift });
                    return true;
                default:
                    return true;
            }
        }
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) return true;
        // 鼠标消息继续落入下方常规分支，以便点击输入框定位光标或点击外部提交退出
    }

    // 3. 常规键鼠交互
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            const UINT vk = static_cast<UINT>(wParam);
            if (MatchesToggleKey(vk)) {
                PushAction(OverlayAction::ToggleOpen);
                return true;
            }
            switch (vk) {
                case VK_ESCAPE:
                case VK_BACK:   PushAction(OverlayAction::BackOrClose); return true;
                case VK_UP:
                case 'W':       PushAction(OverlayAction::NavUp); return true;
                case VK_DOWN:
                case 'S':       PushAction(OverlayAction::NavDown); return true;
                case VK_LEFT:
                case 'A':       PushAction(OverlayAction::NavLeft); return true;
                case VK_RIGHT:
                case 'D':       PushAction(OverlayAction::NavRight); return true;
                // 对齐游戏 inputmap_common.xml：SettingViewUiCommonX = F, SettingViewUiCommonA = Space（同时保留 Enter）
                case 'F':
                case VK_SPACE:
                case VK_RETURN: PushAction(OverlayAction::Activate); return true;
                // 对齐游戏 SubMenuMoveLeft2/Right2 (Z/C) 与 SettingViewSubMenuMoveLeft/Right (Q/E)
                case 'Q':
                case 'Z':
                case VK_PRIOR:  PushAction(OverlayAction::PrevTab); return true;
                case 'E':
                case 'C':
                case VK_NEXT:   PushAction(OverlayAction::NextTab); return true;
                // 对齐游戏 SettingViewUiCommonY：键盘为 R（手柄为 Y）
                case 'R':       PushAction(OverlayAction::ResetDefault); return true;
                case VK_TAB:    PushAction(OverlayAction::SaveSettings); return true;
                default:        break;
            }
            return false;
        }

        case WM_MOUSEMOVE: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            const float mx = static_cast<float>(GET_X_LPARAM(lParam));
            const float my = static_cast<float>(GET_Y_LPARAM(lParam));
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_mouseState.valid || std::fabs(mx - m_mouseState.x) > 0.5f || std::fabs(my - m_mouseState.y) > 0.5f) {
                m_mouseState.moved = true;
            }
            m_mouseState.x = mx;
            m_mouseState.y = my;
            m_mouseState.valid = true;
            return true;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.x = static_cast<float>(GET_X_LPARAM(lParam));
            m_mouseState.y = static_cast<float>(GET_Y_LPARAM(lParam));
            m_mouseState.valid = true;
            m_mouseState.leftDown = true;
            m_mouseState.leftClicked = true;
            return true;
        }

        case WM_LBUTTONUP: {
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
            if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::BackOrClose);
                return true;
            }
            break;
        }

        case WM_MOUSEWHEEL: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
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
    if (!m_mouseState.valid || std::fabs(mx - m_mouseState.x) > 1.0f || std::fabs(my - m_mouseState.y) > 1.0f) {
        m_mouseState.x = mx;
        m_mouseState.y = my;
        m_mouseState.valid = true;
        m_mouseState.moved = true;
        m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
    }
}

void OverlayInput::UpdateGamepad() {
    if (m_menuOpen.load(std::memory_order_acquire)) {
        InstallXInputInlineHooks();
    }
    XINPUT_STATE state{};
    DWORD dwResult = ERROR_DEVICE_NOT_CONNECTED;
    for (DWORD i = 0; i < 4; ++i) {
        dwResult = ReadXInputStateBypass(i, &state);
        if (dwResult == ERROR_SUCCESS) break;
    }

    if (dwResult != ERROR_SUCCESS) {
        m_prevGamepadButtons = 0;
        m_prevLeftTrigger = 0;
        m_prevRightTrigger = 0;
        m_prevToggleComboDown = false;
        return;
    }

    const WORD buttons = state.Gamepad.wButtons;
    const WORD pressed = static_cast<WORD>(buttons & ~m_prevGamepadButtons);
    const ULONGLONG now = GetTickCount64();

    const std::uint32_t padMask = m_togglePadMask.load(std::memory_order_acquire);
    const std::uint32_t curPadBits = crimson::PadButtons(state.Gamepad);
    const bool toggleComboDown = (padMask != 0u) && ((curPadBits & padMask) == padMask);
    if (toggleComboDown && !m_prevToggleComboDown && !m_capturingKeybind.load(std::memory_order_acquire)) {
        m_activeDevice.store(InputDevice::Gamepad, std::memory_order_release);
        PushAction(OverlayAction::ToggleOpen);
        m_prevToggleComboDown = true;
        m_prevGamepadButtons = buttons;
        return;
    }
    m_prevToggleComboDown = toggleComboDown;

    if (!m_menuOpen.load(std::memory_order_acquire)) {
        m_prevGamepadButtons = buttons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        return;
    }

    if (pressed != 0 || std::abs(state.Gamepad.sThumbLX) > 12000 || std::abs(state.Gamepad.sThumbLY) > 12000) {
        m_activeDevice.store(InputDevice::Gamepad, std::memory_order_release);
    }

    if (m_capturingKeybind.load(std::memory_order_acquire)) {
        // 键盘绑定控件绝不接受手柄输入
        if (m_captureMode.load(std::memory_order_acquire) == KeybindCaptureMode::GamepadOnly) {
            std::uint32_t curMask = static_cast<std::uint32_t>(buttons);
            if (state.Gamepad.bLeftTrigger > 120)  curMask |= (1u << 16);
            if (state.Gamepad.bRightTrigger > 120) curMask |= (1u << 17);

            if (now - m_captureStartTick >= 150) {
                if (curMask != 0) {
                    m_capturePadPeakMask |= curMask;
                } else if (m_capturePadPeakMask != 0) {
                    crimson::Binding b{};
                    b.gamepad = true;
                    b.code = m_capturePadPeakMask;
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
        if (pressed & XINPUT_GAMEPAD_B) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_textEvents.cancel = true;
            m_textEvents.keyEvents.push_back({ TextKeyAction::Cancel, false });
        }
        m_prevGamepadButtons = buttons;
        return;
    }

    if (pressed & XINPUT_GAMEPAD_B)              PushAction(OverlayAction::BackOrClose);
    // 对齐游戏 SettingViewUiCommonA / SettingViewUiCommonX：手柄 A 或 X 均可确认/触发按钮
    if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_X)) PushAction(OverlayAction::Activate);
    if (pressed & XINPUT_GAMEPAD_Y)              PushAction(OverlayAction::ResetDefault);
    if (pressed & XINPUT_GAMEPAD_START)          PushAction(OverlayAction::SaveSettings);
    // 对齐游戏 SubMenuMoveLeft2/Right2 (LT/RT) 并兼容 LB/RB
    const bool ltPressed = (state.Gamepad.bLeftTrigger > 120) && (m_prevLeftTrigger <= 120);
    const bool rtPressed = (state.Gamepad.bRightTrigger > 120) && (m_prevRightTrigger <= 120);
    if (ltPressed || (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER))  PushAction(OverlayAction::PrevTab);
    if (rtPressed || (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER)) PushAction(OverlayAction::NextTab);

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
    if (!padBinding.empty() && crimson::ParseBinding(padBinding, pb) && pb.gamepad) {
        m_togglePadMask.store(pb.code, std::memory_order_release);
    } else if (padBinding.empty()) {
        m_togglePadMask.store(0u, std::memory_order_release);
    }
}

bool OverlayInput::MatchesToggleKey(UINT vk) const noexcept {
    const std::uint32_t code = m_toggleKeyCode.load(std::memory_order_acquire);
    if (code == 0u || vk != code) return false;
    const std::uint32_t reqMods = m_toggleKeyMods.load(std::memory_order_acquire);
    if (reqMods == 0u) return true;
    std::uint32_t curMods = 0u;
    if ((::GetKeyState(VK_CONTROL) & 0x8000) != 0) curMods |= 1u;
    if ((::GetKeyState(VK_MENU) & 0x8000) != 0) curMods |= 2u;
    if ((::GetKeyState(VK_SHIFT) & 0x8000) != 0) curMods |= 4u;
    return curMods == reqMods;
}

void OverlayInput::UpdateFrame() {
    if (!m_capturingKeybind.load(std::memory_order_acquire)) {
        const std::uint32_t code = m_toggleKeyCode.load(std::memory_order_acquire);
        const bool keyDown = (code != 0u) && ((::GetAsyncKeyState(static_cast<int>(code)) & 0x8000) != 0) && MatchesToggleKey(code);
        if (keyDown && !m_prevF5Down) {
            HWND fg = GetForegroundWindow();
            HWND attached = m_attachedHwnd.load(std::memory_order_acquire);
            if (!attached && fg) {
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::ToggleOpen);
            }
        }
        m_prevF5Down = keyDown;
    }

    UpdateCursorFallback();
    UpdateGamepad();
}

} // namespace cmm
