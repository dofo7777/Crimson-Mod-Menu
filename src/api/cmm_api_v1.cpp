#include <atomic>
#include "cmm_draw_scope.h"
#include "overlay/cmm_font_stack.h"
#include "rendering/cmm_gfx.h"
#include "rendering/cmm_gpu_draw.h"
#include <cmath>
// v1 适配器只通过函数表对外暴露操作；内部状态由共享服务管理。
// The v1 adapter exposes operations only through its table; shared services own internal state.
#include "crimson_mod_menu_api.h"
#include "cmm_api_versions.h"
#include "cmm_api_guard.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_control_values.h"
#include "core/cmm_log.h"
#include "core/cmm_mod_log.h"
#include "core/cmm_memory_scanner.h"
#include "overlay/hook/cmm_managed_hooks.h"
#include "overlay/hook/cmm_function_hooks.h"
#include "overlay/hook/cmm_dxgi_hook.h"
#include "overlay/hook/cmm_frame_capture.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_text.h"
#include "overlay/ui/cmm_external_text_editor.h"
#include "overlay/ui/cmm_ui_controls.h"
#include "overlay/cmm_font_loader.h"
#include "mod_discovery/cmm_mod_persistence.h"

#include <cstddef>
#include "mod_discovery/cmm_charts.h"
#include "bridge/cmm_i18n.h"
#include <cstring>
#include <algorithm>
#include <memory>
#include <mutex>
#include <unordered_map>
#include "audio/cmm_ui_audio.h"

#ifdef CMM_UNIT_TESTS
namespace cmm::api {
// 仅单元测试：被拒绝的游戏画面声明次数、那一行日志的发出次数与状态，以及可注入的后端。
// Unit tests only: how many game-frame declarations were refused, how often the one log line went out and
// whether it did, plus an injectable backend.
std::atomic<unsigned> gameFrameRefusals{0};
std::atomic<unsigned> gameFrameLogEntries{0};
std::atomic<bool> gameFrameRefusalLogged{false};
std::atomic<bool> gameFrameLogEmitted{false};
std::atomic<int> gameFrameBackendOverride{-1};

// 仅单元测试：“只记录一次”日志的每原因守卫与计数，见 cmm_draw_scope.h 中的 StateLogReason。
// Unit tests only: the per-reason guards and counters for the “log once” messages, see StateLogReason in
// cmm_draw_scope.h.
std::atomic<unsigned> stateLogGuard[static_cast<unsigned>(StateLogReason::Count)];
std::atomic<unsigned> stateLogEntries{0};
std::atomic<unsigned> stateLogLastReason{static_cast<unsigned>(-1)};

void ResetStateLogs() {
    for (auto& guard : stateLogGuard) guard.store(0, std::memory_order_relaxed);
    stateLogEntries.store(0, std::memory_order_relaxed);
    stateLogLastReason.store(static_cast<unsigned>(-1), std::memory_order_relaxed);
}
} // namespace cmm::api
#endif

namespace {

// 游戏帧能力分两档：图层底图（include_game_frame）把副本铺进层目标，命名表面采样（"@background"）把
// 副本直接绑成着色器资源当位图采样。两档在 Present 后端都已接通——被钩住的呈现路径握着游戏交换链，
// 绘制前能把整帧拷进宿主自有纹理；其余后端没有可读副本，两档都拒绝，调用方必须改用自己的兜底内容。
// Game-frame capability comes in two tiers: layer backdrops (include_game_frame) seed the copy into layer
// targets, and named-surface sampling ("@background") binds the copy directly as a shader resource to
// sample as a bitmap. Both tiers are connected on the Present backend — the hooked present path owns the
// game swap chain and copies a whole frame into a host-owned texture before drawing; the other backends
// have no readable copy, so both tiers are refused there and the caller must use its own fallback.
enum class GameFrameCapability { LayerBackdrop, SurfaceSampling };

bool HostOffersGameFrame(GameFrameCapability capability) {
    auto backend = cmm::Overlay::Instance().GetOverlayBackend();
#ifdef CMM_UNIT_TESTS
    // 单元测试注入后端：测试进程里呈现路径从未真正绑定，用注入值代替真实后端做能力判断。
    // Unit tests inject the backend: the present path is never really bound in the test process, so the
    // injected value replaces the real backend for the capability decision.
    const int injected = cmm::api::gameFrameBackendOverride.load(std::memory_order_relaxed);
    if (injected >= 0) backend = static_cast<CrimsonOverlayBackend>(injected);
#endif
    // 只有 Present 后端握着游戏交换链，谈得上在绘制前拷一帧下来；其余后端没有可读副本。
    // 两档能力共用同一份副本， Present 后端上同时放行。
    // Only the Present backend owns the game swap chain, so only there can a frame be copied before drawing;
    // the other backends have no readable copy. Both tiers share the one copy and both pass on the Present
    // backend.
    if (cmm::hook::SupportsGameFrameCapture(backend)) return true;
#ifdef CMM_UNIT_TESTS
    cmm::api::gameFrameRefusals.fetch_add(1, std::memory_order_relaxed);
#endif
    // 只留一行日志。单元测试下用可复位的原子标志做守卫并计数，否则函数局部静态标志会被第一个用例永久置位，
    // ResetGameFrameCounters 清不掉它，后面的用例再也观察不到这一行；gameFrameLogEntries 也因此从未被递增。
    // One log line only. Under unit tests the guard is the resettable atomic and the emission is counted, because a
    // function-local static flag stays set after the first case and ResetGameFrameCounters cannot clear it, which
    // also left gameFrameLogEntries permanently zero.
    bool firstRefusal = false;
#ifdef CMM_UNIT_TESTS
    bool expected = false;
    // 与 StateLogOnce 相同的序：守卫 acq_rel、失败序 acquire，之后写的计数用 acq_rel / release，
    // 因此看到守卫已置位的线程也看得到这些计数。
    // Same ordering as StateLogOnce: acq_rel guard with an acquire failure ordering, and the counters written
    // afterwards use acq_rel / release, so a thread that observes the guard set also observes the counters.
    firstRefusal = cmm::api::gameFrameRefusalLogged.compare_exchange_strong(expected, true,
                                                                            std::memory_order_acq_rel,
                                                                            std::memory_order_acquire);
    if (firstRefusal) {
        cmm::api::gameFrameLogEntries.fetch_add(1, std::memory_order_acq_rel);
        cmm::api::gameFrameLogEmitted.store(true, std::memory_order_release);
    }
#else
    static std::atomic_flag logged = ATOMIC_FLAG_INIT;
    firstRefusal = !logged.test_and_set(std::memory_order_relaxed);
#endif
    if (firstRefusal) {
        // 日志带上被拒的能力档位：两档现在共用同一个后端闸口，拒绝时一眼能看出是哪一档没有被满足。
        // The log line carries the refused tier: both tiers now share one backend gate, so a refusal shows
        // at a glance which tier went unmet.
        cmm::LogInfo("overlay_game_frame_sampler_unavailable=1; backend=%d; capability=%d; fallback=caller",
                     static_cast<int>(backend), static_cast<int>(capability));
    }
    return false;
}

// C API：注册 Mod，成功返回 1
// C API: register a mod, returns 1 on success
int Register(const CrimsonModRegistration* reg) {
    return cmm::api::Guarded("Register", 0, [&] {
        if (!cmm::ModRegistry::Instance().RegisterMod(reg)) return 0;
        cmm::LogInfo("Registered mod id='%s' version='%s' homepage=%u",
                     reg->mod_id ? reg->mod_id : "?",
                     reg->mod_version ? reg->mod_version : "?",
                     static_cast<unsigned>(reg->has_homepage));
        return 1;
    });
}

// C API：注销 Mod
// C API: unregister a mod
int UnregisterRegistration(const char* mod_id, std::uint64_t owner) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("Unregister", 0, [&] {
        if (!cmm::ModRegistry::Instance().UnregisterMod(mod_id, owner)) return 0;
        cmm::hook::ManagedHookManager::Instance().ReleaseRetiredWindowsHooks(mod_id);
        cmm::LogInfo("Unregistered mod id='%s'", mod_id);
        return 1;
    });
}

int Unregister(const char* mod_id) { return UnregisterRegistration(mod_id, 0); }

// 将用户数据和执行释放函数的模块保留到最后一个宿主快照退出。
// Keep the callback context and the module containing its release function through the last host snapshot.
std::shared_ptr<void> RetainCallbackData(void* data, const CrimsonCallbackLifetime* lifetime) {
    if (!data || !lifetime || !lifetime->retain || !lifetime->release) return {};
    HMODULE releaseModule = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(lifetime->release), &releaseModule)) return {};
    std::shared_ptr<void> module(releaseModule, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); });
    lifetime->retain(data);
    return std::shared_ptr<void>(data, [release = lifetime->release, module = std::move(module)](void* value) {
        release(value);
    });
}

// C API：设置按键过滤策略；不改变旧设置项结构的布局。
// C API: set binding filters without changing the legacy setting-item layout.
int SetBindingFilter(const char* mod_id,const char* tab_key,const char* item_key,const CrimsonBindingFilter* filter) {
    if (!mod_id || !item_key) return 0;
    return cmm::api::Guarded("SetBindingFilter", 0, [&] { return cmm::ModRegistry::Instance().SetBindingFilter(mod_id,tab_key ? tab_key : "",item_key,filter) ? 1 : 0; });
}

// C API：运行时替换设置项的完整数据。
// C API: replace a setting item's complete data at runtime.
int UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item) {
    if (!mod_id || !item_key || !new_item) return 0;
    return cmm::api::Guarded("UpdateItem", 0, [&] { return cmm::ModRegistry::Instance().UpdateItem(mod_id, tab_key ? tab_key : "", item_key, *new_item) ? 1 : 0; });
}

// C API：直接更新页签内容（new_content 可为 NULL，表示使缓存失效）
// C API: update tab content directly (NULL new_content invalidates the cache)
int UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content) {
    if (!mod_id || !mod_id[0] || !tab_key || !tab_key[0]) return 0;
    return cmm::api::Guarded("UpdateTabContent", 0, [&] { return cmm::ModRegistry::Instance().UpdateTabContent(mod_id, tab_key, new_content) ? 1 : 0; });
}

// C API：设置分区可见性
// C API: set section visibility
int SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible) {
    if (!mod_id || !section_key) return 0;
    return cmm::api::Guarded("SetSectionVisible", 0, [&] { return cmm::ModRegistry::Instance().SetSectionVisible(mod_id, tab_key ? tab_key : "", section_key, visible != 0) ? 1 : 0; });
}

// C API：打开自定义页面
// C API: open a custom page
int OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data) {
    if (!mod_id || !page_id || !callbacks) return 0;
    return cmm::api::Guarded("OpenCustomPage", 0, [&] { return cmm::ModRegistry::Instance().OpenCustomPage(mod_id, page_id, callbacks, user_data) ? 1 : 0; });
}

// C API：关闭自定义页面（mod_id 传 NULL 表示无条件关闭）
// C API: close the custom page (NULL mod_id closes unconditionally)
int CloseCustomPage(const char* mod_id) {
    return cmm::api::Guarded("CloseCustomPage", 0, [&] { return cmm::ModRegistry::Instance().CloseCustomPage(mod_id ? mod_id : "") ? 1 : 0; });
}

// C API：查询当前屏幕上可见的条目列表
// C API: query the items currently visible on screen
int GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("GetVisibleItems", 0, [&] { return cmm::ModRegistry::Instance().GetVisibleItems(mod_id, out_items, max_count, out_total_count) ? 1 : 0; });
}

// C API：查询 Mod Menu 是否处于打开状态。
// C API: query whether the Mod Menu is currently open.
int IsMenuOpen(void) {
    return cmm::api::Guarded("IsMenuOpen", 0, [&] { return cmm::Overlay::Instance().IsOpen() ? 1 : 0; });
}

CrimsonTextEditorHandle CreateTextEditor(const char* initial_utf8, uint32_t max_bytes, int multiline) {
    return cmm::api::Guarded("CreateTextEditor", CrimsonTextEditorHandle{}, [&] { return cmm::ui::CreateTextEditor(initial_utf8, max_bytes, multiline); });
}

void DestroyTextEditor(CrimsonTextEditorHandle editor) {
    cmm::api::GuardedVoid("DestroyTextEditor", [&] { cmm::ui::DestroyTextEditor(editor); });
}

void DefaultTextEditorStyle(CrimsonTextEditorStyle* style) {
    cmm::api::GuardedVoid("DefaultTextEditorStyle", [&] { cmm::ui::DefaultTextEditorStyle(style); });
}


uint32_t GetTextEditorText(CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity) {
    return cmm::api::Guarded("GetTextEditorText", uint32_t{0}, [&] { return cmm::ui::GetTextEditorText(editor, buffer, capacity); });
}

int SetTextEditorText(CrimsonTextEditorHandle editor, const char* text_utf8) {
    return cmm::api::Guarded("SetTextEditorText", 0, [&] { return cmm::ui::SetTextEditorText(editor, text_utf8); });
}

int FocusTextEditor(CrimsonTextEditorHandle editor) {
    return cmm::api::Guarded("FocusTextEditor", 0, [&] { return cmm::ui::FocusTextEditor(editor); });
}



int RefreshImpl(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    auto& registry = cmm::ModRegistry::Instance();
    if (scope == CRIMSON_REFRESH_MOD_LIST) {
        if ((mod_id && *mod_id) || (tab_key && *tab_key)) return 0;
        registry.RefreshModList();
        return 1;
    }
    if (!mod_id || !*mod_id) return 0;
    switch (scope) {
        case CRIMSON_REFRESH_MOD: return (!tab_key || !*tab_key) && registry.RefreshTab(mod_id, "");
        case CRIMSON_REFRESH_TABS: return (!tab_key || !*tab_key) && registry.UpdateTabs(mod_id);
        case CRIMSON_REFRESH_TAB: return tab_key && *tab_key && (registry.RefreshTab(mod_id, tab_key) || registry.UpdateTabContent(mod_id, tab_key, nullptr));
        default: return 0;
    }
}

int Refresh(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    return cmm::api::Guarded("Refresh", 0, [&] { return RefreshImpl(mod_id, tab_key, scope); });
}

int SetItemCallbacks(const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks) {
    return cmm::api::Guarded("SetItemCallbacks", 0, [&] { return (mod_id && item_key && cmm::ModRegistry::Instance().SetItemCallbacks(mod_id, item_key, callbacks)) ? 1 : 0; });
}

template<int Slot>
int RetiredDraw(const char* name) {
    static std::atomic_flag logged = ATOMIC_FLAG_INIT;
    if (!logged.test_and_set(std::memory_order_relaxed))
        cmm::LogError("Deprecated drawing API %s is unavailable. Rebuild the mod with the current Crimson Mod Menu SDK.", name);
    return 0;
}

// 已移除的帧信息查询：保留槽位并恒返回 0，使后面所有成员的偏移保持不变
// Retired frame-info query: the slot stays and always returns 0 so every later member keeps its offset
int GetOverlayFrameInfo(void*) {
    return cmm::api::Guarded("GetOverlayFrameInfo", 0, [] { return 0; });
}
// 帧号计数器：返回自进程启动以来被接受的呈现帧数，单调递增，供模组按帧号做时序
// Frame counter: returns the accepted presented frames since process start, monotonically increasing, for mod frame timing
uint64_t GetFrameCounter() {
    return cmm::api::Guarded("GetFrameCounter", uint64_t{0}, [] {
        return cmm::hook::DxgiPresentHookEngine::Instance().GetFrameCounter();
    });
}
// 宽字符路径转 UTF-8，容量不足返回 0
// Convert a wide path to UTF-8, returning 0 when the buffer is too small
int CopyWidePath(const std::wstring& path, char* out_path, uint32_t capacity) {
    if (!out_path || capacity == 0) return 0;
    const int size = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, out_path, static_cast<int>(capacity), nullptr, nullptr);
    return size > 0 ? 1 : 0;
}

int GetModDataDir(const char* mod_id, char* out_path, uint32_t capacity) {
    return cmm::api::Guarded("GetModDataDir", 0, [&] {
        std::wstring dir;
        return (mod_id && cmm::ModDataDirectoryPath(mod_id, &dir) && CopyWidePath(dir, out_path, capacity)) ? 1 : 0;
    });
}

int GetModFilePath(const char* mod_id, const char* relative, char* out_path, uint32_t capacity) {
    return cmm::api::Guarded("GetModFilePath", 0, [&] {
        std::wstring path;
        return (mod_id && cmm::ModFilePath(mod_id, relative, &path) && CopyWidePath(path, out_path, capacity)) ? 1 : 0;
    });
}

CrimsonFileHandle FileOpen(const char* mod_id, const char* relative, uint32_t mode) {
    return cmm::api::Guarded("FileOpen", static_cast<CrimsonFileHandle>(nullptr), [&] {
        return mod_id ? cmm::ModFileOpen(mod_id, relative, mode) : nullptr;
    });
}

int64_t FileRead(CrimsonFileHandle file, void* buffer, uint32_t bytes) {
    if (!file || !buffer || bytes == 0) return -1;
    DWORD read = 0;
    return ReadFile(static_cast<HANDLE>(file), buffer, bytes, &read, nullptr) ? static_cast<int64_t>(read) : -1;
}

int64_t FileWrite(CrimsonFileHandle file, const void* buffer, uint32_t bytes) {
    if (!file || !buffer || bytes == 0) return -1;
    DWORD written = 0;
    return WriteFile(static_cast<HANDLE>(file), buffer, bytes, &written, nullptr) ? static_cast<int64_t>(written) : -1;
}

int FileSeek(CrimsonFileHandle file, int64_t offset, int origin) {
    if (!file) return 0;
    LARGE_INTEGER distance{};
    distance.QuadPart = offset;
    return SetFilePointerEx(static_cast<HANDLE>(file), distance, nullptr, static_cast<DWORD>(origin)) ? 1 : 0;
}

int64_t FileSize(CrimsonFileHandle file) {
    if (!file) return -1;
    LARGE_INTEGER size{};
    return GetFileSizeEx(static_cast<HANDLE>(file), &size) ? size.QuadPart : -1;
}

int FileFlush(CrimsonFileHandle file) {
    return file && FlushFileBuffers(static_cast<HANDLE>(file)) ? 1 : 0;
}

void FileClose(CrimsonFileHandle file) {
    if (file) CloseHandle(static_cast<HANDLE>(file));
}

int FileReplace(const char* mod_id, const char* temporary_relative, const char* target_relative) {
    return cmm::api::Guarded("FileReplace", 0, [&] {
        return (mod_id && cmm::ModFileReplace(mod_id, temporary_relative, target_relative)) ? 1 : 0;
    });
}

int FileDelete(const char* mod_id, const char* relative) {
    return cmm::api::Guarded("FileDelete", 0, [&] {
        return (mod_id && cmm::ModFileDelete(mod_id, relative)) ? 1 : 0;
    });
}

int FileExists(const char* mod_id, const char* relative) {
    return cmm::api::Guarded("FileExists", 0, [&] {
        std::wstring path;
        return (mod_id && cmm::ModFilePath(mod_id, relative, &path) &&
                GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    });
}

int FileImportLegacy(const char* mod_id, const char* source_path, const char* target_relative, int overwrite) {
    return cmm::api::Guarded("FileImportLegacy", 0, [&] {
        return (mod_id && cmm::ModFileImportLegacy(mod_id, source_path, target_relative, overwrite != 0)) ? 1 : 0;
    });
}

CrimsonDialogHandle ShowDialog(const char* mod_id, const CrimsonDialogOptions* options) {
    return cmm::api::Guarded("ShowDialog", CrimsonDialogHandle{}, [&] { return mod_id && options ? cmm::ModRegistry::Instance().ShowDialog(mod_id, *options) : 0; });
}

int CloseDialog(const char* mod_id, CrimsonDialogHandle dialog) {
    return cmm::api::Guarded("CloseDialog", 0, [&] { return (mod_id && cmm::ModRegistry::Instance().CloseDialog(mod_id, dialog)) ? 1 : 0; });
}

CrimsonDialogHandle ShowKnowledgePopup(const char* mod_id, const CrimsonKnowledgePopup* popup) {
    return cmm::api::Guarded("ShowKnowledgePopup", CrimsonDialogHandle{}, [&] {
        return mod_id && popup ? cmm::ModRegistry::Instance().ShowKnowledgePopup(mod_id, *popup) : 0;
    });
}

int SetTabActions(const char* mod, const char* tab, const CrimsonTabAction* actions, uint32_t count) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabActions(mod, tab, actions, count); } catch (...) { return 0; }
}
int SetModKeyHints(const char* mod, const CrimsonKeyHint* hints, uint32_t count) {
    if (!mod) return 0;
    try { return cmm::ModRegistry::Instance().SetModKeyHints(mod, hints, count); } catch (...) { return 0; }
}
int SetTabManaged(const char* mod, const char* tab, int managed) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabManaged(mod, tab, managed != 0); } catch (...) { return 0; }
}
int SetItemPresentation(const char* mod, const char* tab, const char* item, uint32_t flags) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemPresentation(mod, tab, item, flags); } catch (...) { return 0; }
}
// 轮盘条目标志在返回前复制键名；0 恢复默认，非法标志位返回 0。
// Radial item flags copy the keys before returning; 0 restores the default and invalid bits return 0.
int SetItemRadial(const char* mod, const char* tab, const char* item, uint32_t flags) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadial(mod, tab, item, flags) ? 1 : 0; } catch (...) { return 0; }
}
// 轮盘条目配置与运行时状态更新在返回前复制所有文本；校验失败返回 0。
// Radial item options and runtime state updates copy all strings before returning; invalid inputs return 0.
int SetItemRadialOptions(const char* mod, const char* tab, const char* item, const CrimsonRadialItemOptions* options) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadialOptions(mod, tab, item, options) ? 1 : 0; } catch (...) { return 0; }
}
int SetItemRadialState(const char* mod, const char* tab, const char* item, const CrimsonRadialItemState* state) {
    if (!mod || !tab || !item || !state) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadialState(mod, tab, item, state) ? 1 : 0; } catch (...) { return 0; }
}
int SetItemIcon(const char* mod, const char* tab, const char* item, const CrimsonItemIcon* icon) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemIcon(mod, tab, item, icon); } catch (...) { return 0; }
}
// 提示文本在返回前复制；空指针或空串清除该行的提示。
// Tooltip text is copied before returning; a null pointer or an empty string clears the row's tooltip.
int SetItemTooltip(const char* mod, const char* tab, const char* item, const char* text) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemTooltip(mod, tab, item, text) ? 1 : 0; } catch (...) { return 0; }
}

int SetItemChart(const char* mod, const char* tab, const char* item, const CrimsonChart* chart) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemChart(mod, tab, item, chart) ? 1 : 0; } catch (...) { return 0; }
}
// 采样只写入图表环形缓冲，不经过注册表锁或版本。
// Samples go only into the chart ring buffer, bypassing the registry lock and revision.
int PushChartSample(const char* mod, const char* tab, const char* item, uint32_t series, float value) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ChartStore::Instance().Push(mod, tab, item, series, value) ? 1 : 0; } catch (...) { return 0; }
}

int SetTableCellStyles(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count) {
    if (!mod_id || !tab_key || !item_key) return 0;
    try {
        return cmm::ModRegistry::Instance().SetTableCellStyles(mod_id, tab_key, item_key, styles, count) ? 1 : 0;
    } catch (...) { return 0; }
}

int EnableHostPersistence(const char* mod_id, uint32_t flags) {
    if (!mod_id) return 0;
    try { return cmm::ModPersistenceStore::Instance().Enable(mod_id, flags) ? 1 : 0; } catch (...) { return 0; }
}

// 未找到时输出 NONE；字符串缓冲区不足时返回 -1 并报告所需字节数（含结尾零）。
// Output NONE when nothing is stored; a short string buffer returns -1 and reports the required bytes including the terminator.
int GetStoredValue(const char* mod_id, const char* tab_key, const char* item_key,
    CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes) {
    if (out_text_bytes) *out_text_bytes = 0;
    if (!out_value) return CRIMSON_STORED_VALUE_MISSING;
    *out_value = {};
    if (!mod_id || !tab_key || !item_key) return CRIMSON_STORED_VALUE_MISSING;
    try {
        cmm::OwnedSettingValue value;
        if (!cmm::ModPersistenceStore::Instance().GetValue(mod_id, tab_key, item_key, value)) return CRIMSON_STORED_VALUE_MISSING;
        if (value.type != CRIMSON_VALUE_STRING) {
            *out_value = value.ToC();
            return CRIMSON_STORED_VALUE_FOUND;
        }
        if (value.str_val.size() >= UINT32_MAX) return CRIMSON_STORED_VALUE_MISSING;
        const auto required = static_cast<uint32_t>(value.str_val.size() + 1);
        if (out_text_bytes) *out_text_bytes = required;
        out_value->type = CRIMSON_VALUE_STRING;
        if (!text_buffer || text_capacity < required) return CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL;
        std::memcpy(text_buffer, value.str_val.c_str(), required);
        out_value->str_val = text_buffer;
        return CRIMSON_STORED_VALUE_FOUND;
    } catch (...) {
        *out_value = {};
        if (out_text_bytes) *out_text_bytes = 0;
        return CRIMSON_STORED_VALUE_MISSING;
    }
}

int CopyActiveLanguage(char* code, uint32_t capacity) {
    if (!code || !capacity) return 0;
    code[0] = '\0';
    try {
        const auto language = cmm::I18nManager::Instance().GetActiveLanguage();
        if (language.empty() || language == "Auto" || language.size() >= capacity) return 0;
        std::memcpy(code, language.c_str(), language.size() + 1);
        return 1;
    } catch (...) { return 0; }
}

int OverlayState(const char* mod_id, const char* layer_id) {
    if (!mod_id || !layer_id) return 0;
    return cmm::api::Guarded("OverlayState", 0, [&] { return cmm::ModRegistry::Instance().OverlayState(mod_id, layer_id); });
}



CrimsonToastHandle ShowToast(const char* mod, const CrimsonToast* toast) {
    if (!mod || !toast) return 0;
    try { return cmm::ModRegistry::Instance().ShowToast(mod, toast); } catch (...) { return 0; }
}
int CancelToast(const char* mod, CrimsonToastHandle handle) {
    if (!mod || !handle) return 0;
    try { return cmm::ModRegistry::Instance().CancelToast(mod, handle) ? 1 : 0; } catch (...) { return 0; }
}

// 路径命令把几何放在尾字段里：先校验点集，再交给同一批 GPU 实例；任何一条不合格都整批拒绝。
// Path commands carry their geometry in the trailing fields: validate the point set before the batch reaches
// the shared GPU instances, and reject the whole batch if any single command fails.
bool ValidPathCommand(const CrimsonDrawCommand& c) {
    if (c.kind != CRIMSON_DRAW_PATH_FILL && c.kind != CRIMSON_DRAW_PATH_STROKE) return false;
    // 空指针、零点数与超过上限的点数一律拒绝，避免下游按不可信长度读取。
    // Reject a null list, a zero count and any count above the cap so nothing downstream reads an untrusted length.
    const auto limit = c.kind == CRIMSON_DRAW_PATH_STROKE
        ? CRIMSON_DRAW_MAX_STROKE_POINTS : CRIMSON_DRAW_MAX_PATH_POINTS;
    if (!c.path_points || !c.path_point_count || c.path_point_count > limit) return false;
    // 填充需要至少三个顶点构成多边形，描边需要至少两个顶点构成一段线。
    // A fill needs at least three vertices to form a polygon and a stroke needs at least two to form a segment.
    if (c.path_point_count < (c.kind == CRIMSON_DRAW_PATH_STROKE ? 2u : 3u)) return false;
    // 任何非有限坐标都会让三角化与线段退化，因此在进入批次前拦截。
    // Any non-finite coordinate would degenerate the triangulation or the segments, so reject it before the batch.
    for (uint32_t i = 0; i < c.path_point_count; ++i) {
        if (!std::isfinite(c.path_points[i].x) || !std::isfinite(c.path_points[i].y)) return false;
    }
    return true;
}

// 模组绘制状态：绘制目标上真实压入的层，以及每个变换层对应的父变换快照。
// Mod drawing state: the layers really pushed on the drawing target plus the parent transform of every
// transform layer.
struct ModDrawState {
    // FilteredLayer 与 Layer 的区别只有收起方式：带滤镜的图层自己拥有边界，不能再压一层裁剪，
    // 否则投影与模糊在边界外的部分会被裁掉；不带滤镜的图层沿用“裁剪 + 不透明度”两层。
    // FilteredLayer differs from Layer only in how it closes: a filtered layer owns its bounds, so no extra clip is
    // pushed (that would crop the shadow and blur outside the bounds), while a plain layer keeps the pair of a clip
    // and an opacity push.
    enum class Kind : unsigned char { Clip, EllipseClip, PathClip, Transform, Opacity, Layer, FilteredLayer };
    cmm::gfx::Surface* target = nullptr;
    cmm::gfx::Matrix transform{};
    std::vector<cmm::gfx::Matrix> parents;
    std::vector<Kind> kinds;
};
thread_local ModDrawState modDrawState;
// 绘制作用域栈：进入内层作用域时保存外层完整状态，退出时恢复，嵌套作用域不再丢失外层的裁剪、变换与图层记录。
// Drawing-scope stack: entering an inner scope saves the complete outer state and restores it on exit, so nested
// scopes no longer lose the outer clip, transform and layer records.
thread_local std::vector<ModDrawState> modDrawStateStack;

// 每个原因独立的“只记录一次”。旧实现是整个函数共用一个函数内静态标志，任何一条消息发出后别的原因就再也
// 发不出来，等于“每进程一行”而不是“每原因一行”。现在生产环境按原因各用一个函数内静态守卫（语义变为每原因
// 每进程一行，互不抑制），单元测试改用可复位的全局守卫并计数，因此每个原因在每个用例里都可断言。
// “Log once” is tracked per reason. The old implementation shared one function-local static flag across every
// call site, so once any message fired no later reason could ever be written — one line per process instead of one
// line per reason. Production now keeps one static guard per reason (one line per reason per process, unrelated
// warnings no longer suppress each other); unit tests use resettable global guards with counters, so each reason
// can be asserted in each case.
void StateLogOnce(cmm::api::StateLogReason reason, const char* text) {
    const auto index = static_cast<unsigned>(reason);
#ifdef CMM_UNIT_TESTS
    auto& guard = cmm::api::stateLogGuard[index];
#else
    static std::atomic<unsigned> guards[static_cast<unsigned>(cmm::api::StateLogReason::Count)] = {};
    auto& guard = guards[index];
#endif
    unsigned expected = 0;
    // acq_rel 而不是 relaxed：看到守卫已置位的线程也应当看到随后写的计数；失败序显式取 acquire。
    // acq_rel rather than relaxed, so a thread that observes the guard set also observes the counters written
    // after; the failure ordering is spelled out as acquire.
    if (!guard.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) return;
#ifdef CMM_UNIT_TESTS
    cmm::api::stateLogEntries.fetch_add(1, std::memory_order_acq_rel);
    cmm::api::stateLogLastReason.store(index, std::memory_order_release);
#endif
    cmm::LogError("%s", text);
}

void StatePush(ModDrawState::Kind kind) { modDrawState.kinds.push_back(kind); }

int StateLayerDepth() {
    int depth = 0;
    for (const auto kind : modDrawState.kinds)
        if (kind == ModDrawState::Kind::Layer || kind == ModDrawState::Kind::FilteredLayer) ++depth;
    return depth;
}

// 弹出一层状态；类型决定弹哪个栈，图层一次弹掉裁剪与不透明度两层。
// Pop one state layer; the kind decides which stack, and a layer pops its clip and opacity together.
bool StatePop(cmm::gfx::Surface* target) {
    if (!target || modDrawState.kinds.empty()) return false;
    const auto kind = modDrawState.kinds.back();
    modDrawState.kinds.pop_back();
    if (kind == ModDrawState::Kind::Clip || kind == ModDrawState::Kind::EllipseClip ||
        kind == ModDrawState::Kind::PathClip) {
        target->PopAxisAlignedClip();
    } else if (kind == ModDrawState::Kind::Opacity) {
        target->PopLayer();
    } else if (kind == ModDrawState::Kind::Layer) {
        target->PopLayer();
        target->PopAxisAlignedClip();
    } else if (kind == ModDrawState::Kind::FilteredLayer) {
        // 带滤镜的图层没有额外裁剪：PopLayer 自己按图层作用域收起，投影因此在边界外仍然可见。
        // A filtered layer has no extra clip: PopLayer closes its own layer scope, so the shadow stays visible
        // outside the bounds.
        target->PopLayer();
    } else if (!modDrawState.parents.empty()) {
        modDrawState.transform = modDrawState.parents.back();
        modDrawState.parents.pop_back();
        target->SetTransform(modDrawState.transform);
    }
    return true;
}

// 命名离屏表面的可写名称集合，与 GpuDrawBatch::Valid 里的 WritableSurfaceName 逐字镜像，因此公开提交
// 路由与实例批次对同一份命令作出同一个决定。
// The writable named-surface set, mirrored verbatim from WritableSurfaceName in GpuDrawBatch::Valid, so the
// public submission route and the instance batch decide identically on one command set.
bool ValidWritableSurfaceName(const char* name) {
    return name && (std::strcmp(name, cmm::rendering::kSurfaceAux) == 0 ||
                    std::strcmp(name, cmm::rendering::kSurfaceAux2) == 0);
}

// 图层描述校验：指针、struct_size、滤镜链长度与嵌套深度都在进入绘制前拦下。
// Layer descriptor validation: pointer, struct_size, filter chain length and nesting depth are all rejected
// before any drawing happens.
bool ValidLayerBegin(const CrimsonDrawCommand& c) {
    if (!c.paint) return false;
    if (c.paint->struct_size < offsetof(CrimsonDrawPaint, layer) + sizeof(c.paint->layer)) return false;
    const CrimsonLayerEffect* layer = c.paint->layer;
    if (!layer) return false;
    if (layer->struct_size < offsetof(CrimsonLayerEffect, include_game_frame) + sizeof(layer->include_game_frame))
        return false;
    if (!std::isfinite(layer->left) || !std::isfinite(layer->top) ||
        !std::isfinite(layer->right) || !std::isfinite(layer->bottom) ||
        layer->right <= layer->left || layer->bottom <= layer->top ||
        !std::isfinite(layer->opacity) || layer->opacity < 0.0f || layer->opacity > 1.0f) return false;
    // 滤镜链不在这里拒绝整批。畸形的链（struct_size 过短、edge 越界、filters 为空、数量超过上限）由
    // SubmitDrawCommands 按 GpuDrawBatch::Append 的口径整条作废：图层按不带滤镜绘制并只记录一条日志，
    // 两条路线因此对同一份命令作出同一个决定，而不是公开提交路整批归零而记录路照画。
    // Filter chains are not refused here. A malformed chain (short struct_size, out-of-range edge, null filters or
    // more entries than the cap) is dropped whole by SubmitDrawCommands, matching GpuDrawBatch::Append: the layer
    // draws unfiltered with one logged line, so both routes decide the same way on the same commands instead of the
    // public submission route losing the whole batch while the recording route draws on.
    // 游戏画面：与注册路线共用同一个判断，因此计数与那一条日志在两条路径上都成立，不会有一条悄悄返回。
    // Present 后端已接通图层底图，这里放行；其余后端仍然整批拒绝。
    // Game frame: the same helper the registration route uses, so the refusal counter and the single log line hold
    // on both routes instead of one of them returning silently. The Present backend now offers layer backdrops,
    // so this passes there; other backends still refuse the whole batch.
    if (layer->include_game_frame && !HostOffersGameFrame(GameFrameCapability::LayerBackdrop)) return false;
    // 滤镜：D3D11 与 D3D12 都实现了图层滤镜（模糊、投影、色彩矩阵、着色与噪点），因此这里不拒绝整批；
    // 取不到滤镜能力的绘制目标按不带滤镜绘制并只记录一次。
    // Filters: both D3D11 and D3D12 implement the layer filters (blur, shadow, colour matrix, tint and noise), so
    // the batch is not refused here; a drawing target without filter support draws the layer unfiltered and logs
    // once.
    return StateLayerDepth() < static_cast<int>(CRIMSON_MAX_LAYER_DEPTH);
}

// 整批预演状态栈，避免后半段命令失败时前半段已经落到目标上。
// Simulate the state stack for the whole batch so an invalid tail never leaves a partially drawn prefix.
// 深度检查使用增量计数器而非每次扫描整个栈，把 O(n×d) 降为 O(n)，避免大批次命令在深栈下产生二次开销。
// Depth checks use incremental counters instead of scanning the whole stack per command, reducing O(n×d) to O(n)
// so large batches on deep stacks no longer incur quadratic cost.
bool ValidStateSequence(const CrimsonDrawCommand* commands, uint32_t count,
                        const std::vector<ModDrawState::Kind>& initial, bool surfaceTarget,
                        unsigned surfaceClipDepth, bool gpuSink) {
    if (!surfaceTarget) {
        for (uint32_t i = 0; i < count; ++i) {
            if (commands[i].kind > CRIMSON_DRAW_STATE_POP && commands[i].kind != CRIMSON_DRAW_MESH &&
                commands[i].kind != CRIMSON_DRAW_STATE_CLIP_ELLIPSE &&
                commands[i].kind != CRIMSON_DRAW_STATE_CLIP_PATH &&
                commands[i].kind != CRIMSON_DRAW_IMAGE &&
                !(gpuSink && (commands[i].kind == CRIMSON_DRAW_LAYER_BEGIN ||
                              commands[i].kind == CRIMSON_DRAW_LAYER_END ||
                              // 实例批次已实现变换与不透明度状态（GpuDrawBatch::ApplyState），
                              // 因此 GPU 汇点不再把这两种基本状态命令整批拒之门外。
                              // The instance batch now implements the transform and opacity states
                              // (GpuDrawBatch::ApplyState), so the GPU sink no longer refuses these two basic state
                              // commands for the whole batch.
                              commands[i].kind == CRIMSON_DRAW_STATE_TRANSFORM ||
                              commands[i].kind == CRIMSON_DRAW_STATE_OPACITY ||
                              // 命名离屏表面由实例批次实现（D3D11 与 D3D12 后端），GPU 汇点同样接受。
                              // Named offscreen surfaces are implemented by the instance batch (D3D11 and D3D12
                              // backends), so the GPU sink accepts these too.
                              commands[i].kind == CRIMSON_DRAW_OFFSCREEN_BEGIN ||
                              commands[i].kind == CRIMSON_DRAW_OFFSCREEN_END ||
                              commands[i].kind == CRIMSON_DRAW_SURFACE_REGION))) return false;
        }
        return true;
    }
    auto stack = initial;
    // 初始栈的各类深度只统计一次，之后随 push/pop 增量维护。
    // Initial stack depths are counted once, then maintained incrementally on push/pop.
    unsigned clipDepth = 0;
    unsigned pathClipDepth = 0;
    unsigned layerDepth = 0;
    for (const auto state : initial) {
        if (state == ModDrawState::Kind::Clip || state == ModDrawState::Kind::EllipseClip ||
            state == ModDrawState::Kind::PathClip) {
            ++clipDepth;
            if (state == ModDrawState::Kind::PathClip) ++pathClipDepth;
        }
        if (state == ModDrawState::Kind::Layer) ++layerDepth;
    }
    const unsigned initialApiClipDepth = clipDepth;
    const unsigned baseClipDepth = surfaceClipDepth >= initialApiClipDepth
        ? surfaceClipDepth - initialApiClipDepth : 0u;
    for (uint32_t i = 0; i < count; ++i) {
        const auto kind = commands[i].kind;
        if (kind == CRIMSON_DRAW_STATE_CLIP || kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE ||
            kind == CRIMSON_DRAW_STATE_CLIP_PATH) {
            if (kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE &&
                (commands[i].right <= commands[i].left || commands[i].bottom <= commands[i].top)) return false;
            if (kind == CRIMSON_DRAW_STATE_CLIP_PATH &&
                (!commands[i].path_points || commands[i].path_point_count < 3 ||
                 commands[i].path_point_count > CRIMSON_DRAW_MAX_CLIP_PATH_POINTS ||
                 commands[i].right <= commands[i].left || commands[i].bottom <= commands[i].top)) return false;
            if (baseClipDepth + clipDepth >= CRIMSON_MAX_CLIP_DEPTH)
                return false;
            if (kind == CRIMSON_DRAW_STATE_CLIP_PATH &&
                pathClipDepth >= static_cast<unsigned>(CRIMSON_MAX_CLIP_PATH_DEPTH)) return false;
            const auto pushed = kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE ? ModDrawState::Kind::EllipseClip :
                (kind == CRIMSON_DRAW_STATE_CLIP_PATH ? ModDrawState::Kind::PathClip : ModDrawState::Kind::Clip);
            stack.push_back(pushed);
            ++clipDepth;
            if (pushed == ModDrawState::Kind::PathClip) ++pathClipDepth;
        }
        else if (kind == CRIMSON_DRAW_STATE_TRANSFORM) stack.push_back(ModDrawState::Kind::Transform);
        else if (kind == CRIMSON_DRAW_STATE_OPACITY) stack.push_back(ModDrawState::Kind::Opacity);
        else if (kind == CRIMSON_DRAW_LAYER_BEGIN) {
            if (layerDepth >= static_cast<unsigned>(CRIMSON_MAX_LAYER_DEPTH)) return false;
            stack.push_back(ModDrawState::Kind::Layer);
            ++layerDepth;
        } else if (kind == CRIMSON_DRAW_LAYER_END) {
            if (stack.empty() || stack.back() != ModDrawState::Kind::Layer) return false;
            stack.pop_back();
            --layerDepth;
        } else if (kind == CRIMSON_DRAW_STATE_POP) {
            if (stack.empty() || stack.back() == ModDrawState::Kind::Layer) return false;
            const auto popped = stack.back();
            stack.pop_back();
            if (popped == ModDrawState::Kind::Clip || popped == ModDrawState::Kind::EllipseClip ||
                popped == ModDrawState::Kind::PathClip) {
                --clipDepth;
                if (popped == ModDrawState::Kind::PathClip) --pathClipDepth;
            }
        } else if (kind == CRIMSON_DRAW_OFFSCREEN_BEGIN || kind == CRIMSON_DRAW_OFFSCREEN_END ||
                   kind == CRIMSON_DRAW_SURFACE_REGION) {
            // 网格不再在这里拒绝：直通绘制目标已有自己的三角形发射器（Surface::FillMesh），
            // 与实例批次同一条 kind 8 发射，两条路线都接受该类型。
            // Mesh is no longer refused here: the direct drawing target has its own triangle emitter
            // (Surface::FillMesh) taking the same kind 8 emission as the instance batch, so both routes accept it.
            return false;
        }
    }
    return true;
}

// 绘制作用域进入与退出：登记目标并在退出时回卷模组没有弹出的层。
// Draw scope entry and exit: register the target and unwind any layer a mod left pushed.
} // namespace

void cmm::api::BeginDrawState(void* target) {
    modDrawStateStack.push_back(modDrawState);
    modDrawState = ModDrawState{};
    modDrawState.target = static_cast<cmm::gfx::Surface*>(target);
    modDrawState.transform = modDrawState.target ? modDrawState.target->GetTransform() : cmm::gfx::Matrix{};
}

void cmm::api::EndDrawState() {
    auto* target = modDrawState.target;
    while (target && !modDrawState.kinds.empty()) StatePop(target);
    // 恢复进入本作用域前保存的外层状态；没有外层作用域时回退为清空。
    // Restore the outer state saved on entry; fall back to clearing when there is no outer scope.
    if (!modDrawStateStack.empty()) {
        modDrawState = std::move(modDrawStateStack.back());
        modDrawStateStack.pop_back();
        return;
    }
    modDrawState.kinds.clear();
    modDrawState.parents.clear();
    modDrawState.target = nullptr;
}

namespace {

// 常驻图像注册表：登记时复制一次像素，之后每帧只按标识取用，因此行材质之类的反复绘制不会重传。
// The resident image registry copies pixels once at registration and later looks them up by identity only, so
// repeatedly drawn artwork such as row materials never travels again.
// 位图在首次绘制时创建并保留：位图身份进程内唯一且 revision 不变，图集据此不再重复上传。
// The bitmap is created on the first draw and kept: its identity is process-wide unique and its revision stays
// put, which is what keeps the atlas from re-uploading it.
struct ResidentImageEntry {
    // 像素由 shared_ptr 共享持有：查询把所有权保留到消费方同线程同步复制完成，另一线程的 DestroyImage
    // 擦除登记表条目时释放不掉调用方尚未读完的像素。
    // Pixels are held by shared_ptr: a lookup keeps ownership until the consumer's synchronous same-thread copy
    // finishes, so a DestroyImage on another thread cannot free pixels the caller is still reading when it erases
    // the registry entry.
    std::shared_ptr<const std::vector<std::uint8_t>> pixels;
    unsigned width = 0;
    unsigned height = 0;
    std::uint64_t revision = 1;
    Microsoft::WRL::ComPtr<cmm::gfx::Bitmap> bitmap;
};

// 一个模组每帧只需几条命令，但每帧重新登记会耗尽内存，因此给注册表一个明确上限。
// A mod needs only a handful of commands per frame, while registering every frame would exhaust memory, so the
// registry has an explicit ceiling.
constexpr std::size_t kMaxResidentImages = 4096;

std::mutex residentImageMutex;
std::unordered_map<std::uint64_t, ResidentImageEntry> residentImages;
// 每线程保留最近一次查询的像素所有权：批次在提供者返回后同线程同步复制像素，下一次查询之前旧像素不会被释放。
// Per-thread retention of the most recent lookup's pixel ownership: the batch copies pixels synchronously on the
// same thread after the provider returns, so the previous lookup's pixels stay alive until the next lookup.
thread_local std::shared_ptr<const std::vector<std::uint8_t>> retainedLookupPixels;
// 标识从 2^40 起：图集缓存按标识登记常驻界面位图，而 gfx::Bitmap 的身份也从 1 起单调递增，
// 两个序列若重叠，批次就会把宿主的位图当成模组的常驻图像（或反过来）而画错内容。
// Identities start at 2^40 because the atlas caches resident UI bitmaps by identity and gfx::Bitmap identities
// also start at 1 and increase, so overlapping ranges would make the batch mistake one for the other.
constexpr std::uint64_t kResidentImageIdBase = 1ull << 40;
std::uint64_t nextResidentImageId = kResidentImageIdBase;

bool ResidentImageSize(std::uint64_t id, unsigned* width, unsigned* height) {
    std::lock_guard<std::mutex> lock(residentImageMutex);
    const auto found = residentImages.find(id);
    if (found == residentImages.end()) return false;
    if (width) *width = found->second.width;
    if (height) *height = found->second.height;
    return true;
}

Microsoft::WRL::ComPtr<cmm::gfx::Bitmap> ResidentBitmap(std::uint64_t id, cmm::gfx::Surface* target) {
    if (!id || !target) return nullptr;
    std::lock_guard<std::mutex> lock(residentImageMutex);
    const auto found = residentImages.find(id);
    if (found == residentImages.end()) return nullptr;
    auto& entry = found->second;
    if (!entry.bitmap &&
        !target->CreateBitmapFromPixels(entry.pixels->data(), entry.width, entry.height, entry.width * 4u,
                                        &entry.bitmap)) return nullptr;
    return entry.bitmap;
}

// 登记一张常驻图像；像素被复制，调用方可以在返回后释放自己的缓冲区。
// Register a resident image; the pixels are copied, so the caller may free its buffer once it returns.
std::uint64_t CreateImage(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height,
                          std::uint32_t stride, std::uint32_t byte_count) {
    return cmm::api::Guarded<std::uint64_t>("CreateImage", 0, [&]() -> std::uint64_t {
        // 行跨距与字节数必须自洽，否则复制会读到调用方缓冲区之外。
        // The row pitch and the byte count must agree, or the copy would read past the caller's buffer.
        if (!pixels || !width || !height) return 0;
        if (std::uint64_t(width) * 4u > stride || std::uint64_t(stride) * height > byte_count) return 0;
        ResidentImageEntry entry;
        entry.width = width;
        entry.height = height;
        std::vector<std::uint8_t> copied(std::size_t(width) * height * 4u);
        for (unsigned y = 0; y < height; ++y)
            std::memcpy(copied.data() + std::size_t(y) * width * 4u, pixels + std::size_t(y) * stride,
                        std::size_t(width) * 4u);
        entry.pixels = std::make_shared<std::vector<std::uint8_t>>(std::move(copied));
        std::lock_guard<std::mutex> lock(residentImageMutex);
        if (residentImages.size() >= kMaxResidentImages) {
            StateLogOnce(cmm::api::StateLogReason::ResidentImageLimit,
                         "create_image refused: resident image limit reached; reuse identities instead of "
                         "registering every frame");
            return 0;
        }
        const std::uint64_t id = nextResidentImageId++;
        if (!residentImages.emplace(id, std::move(entry)).second) return 0;
        return id;
    });
}

// 释放常驻图像；未知或已释放的标识被忽略，因此重复释放不会破坏其他模组的图像。
// Release a resident image; an unknown or already released identity is ignored, so a double release cannot
// destroy another mod's image.
void DestroyImage(std::uint64_t image_id) {
    cmm::api::GuardedVoid("DestroyImage", [&]() {
        if (!image_id) return;
        std::lock_guard<std::mutex> lock(residentImageMutex);
        residentImages.erase(image_id);
    });
}

// 原地更新常驻图像像素：要求标识有效且宽高与登记时一致；返回 1 表示成功，0 表示失败。
// Update a resident image's pixels in place: requires a valid identity and matching dimensions; returns 1 on
// success and 0 on failure.
int UpdateImage(std::uint64_t image_id, const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height,
                std::uint32_t stride, std::uint32_t byte_count) {
    return cmm::api::Guarded<int>("UpdateImage", 0, [&]() -> int {
        if (!image_id || !pixels || !width || !height) return 0;
        if (std::uint64_t(width) * 4u > stride || std::uint64_t(stride) * height > byte_count) return 0;
        std::vector<std::uint8_t> copied(std::size_t(width) * height * 4u);
        for (unsigned y = 0; y < height; ++y)
            std::memcpy(copied.data() + std::size_t(y) * width * 4u, pixels + std::size_t(y) * stride,
                        std::size_t(width) * 4u);
        auto nextPixels = std::make_shared<std::vector<std::uint8_t>>(std::move(copied));
        std::lock_guard<std::mutex> lock(residentImageMutex);
        const auto found = residentImages.find(image_id);
        if (found == residentImages.end()) return 0;
        auto& entry = found->second;
        if (entry.width != width || entry.height != height) return 0;
        entry.pixels = std::move(nextPixels);
        entry.bitmap.Reset();
        ++entry.revision;
        return 1;
    });
}

// 批次里是否含常驻图像：接收器没有图集位置时用它换一次明确的整批失败。
// Whether the batch contains a resident image, which turns a sink without atlas room into one explicit failure
// instead of a silent skip.
bool ContainsResidentImage(const CrimsonDrawCommand* commands, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (commands[i].kind == CRIMSON_DRAW_IMAGE) return true;
    return false;
}

// 滤镜链是否畸形。口径与 GpuDrawBatch::Append 的 LAYER_BEGIN 分支逐条一致（先看 struct_size 下限，
// 再按 min(struct_size, sizeof) 拷贝，未覆盖的 edge 取镜像默认值，edge 越界即畸形），因此两条路线不会分叉。
// 读取本身也有边界：数量先与上限比较，超过上限一个滤镜都不读；每个滤镜先读自己的 struct_size，
// 再只拷贝该大小覆盖的字节，绝不按调用方声称的长度越界读借来的数组。
// Whether a filter chain is malformed. The rules mirror GpuDrawBatch::Append's LAYER_BEGIN branch one for one (floor
// on struct_size, copy min(struct_size, sizeof), default the uncovered edge to mirror, out-of-range edge is
// malformed), so the two routes cannot diverge. The reads are bounded too: the count is compared with the cap
// before anything is read, and each filter is copied only up to the size it declares.
bool LayerFiltersMalformed(const CrimsonDrawCommand& c) {
    if (c.kind != CRIMSON_DRAW_LAYER_BEGIN || !c.paint) return false;
    if (c.paint->struct_size < offsetof(CrimsonDrawPaint, layer) + sizeof(c.paint->layer)) return false;
    const CrimsonLayerEffect* layer = c.paint->layer;
    if (!layer) return false;
    if (layer->struct_size < offsetof(CrimsonLayerEffect, filter_count) + sizeof(layer->filter_count)) return false;
    const uint32_t declared = layer->filter_count;
    if (!declared) return false;
    // 超过上限：一个滤镜都不读，整条链作废（与 Append 相同，只是 Append 记在操作上、这里记在本批上）。
    // Past the cap: not one filter is read and the whole chain is dropped, exactly as Append does.
    if (declared > CRIMSON_MAX_LAYER_FILTERS) return true;
    if (layer->struct_size < offsetof(CrimsonLayerEffect, filters) + sizeof(layer->filters)) return false;
    const CrimsonLayerFilter* filters = layer->filters;
    if (!filters) return true;
    for (uint32_t i = 0; i < declared; ++i) {
        const uint32_t size = filters[i].struct_size;
        if (size < offsetof(CrimsonLayerFilter, radius)) return true;
        CrimsonLayerFilter copy{};
        std::memcpy(&copy, &filters[i],
                    (std::min)(size, static_cast<uint32_t>(sizeof(CrimsonLayerFilter))));
        if (size <= offsetof(CrimsonLayerFilter, edge)) copy.edge = CRIMSON_BLUR_EDGE_MIRROR;
        if (copy.edge < CRIMSON_BLUR_EDGE_CLAMP || copy.edge > CRIMSON_BLUR_EDGE_WRAP) return true;
        // 滤镜类型必须落在枚举范围内（0 到 CRIMSON_LAYER_NOISE），否则整条链作废。
        // The filter kind must lie within the enum range (0 to CRIMSON_LAYER_NOISE), else the chain is dropped.
        if (copy.kind < CRIMSON_LAYER_BLUR || copy.kind > CRIMSON_LAYER_NOISE) return true;
    }
    return false;
}

int SubmitDrawCommands(const CrimsonDrawCommand* commands, uint32_t count) {
    auto* target = static_cast<cmm::gfx::Surface*>(cmm::api::drawTarget);
    const auto sink = cmm::api::drawSink;
    if ((!sink.append && !target) || !commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS) return 0;
    // The direct target may be a Surface with a GPU instance batch attached; when it is and no command
    // needs the direct-only editor path, the whole batch can delegate to the batch, which fully implements
    // blend modes and shape gradients exactly as the GPU sink route does.
    const bool targetHasBatch = target && target->Ready();
    bool gpuCompatible = targetHasBatch;
    if (gpuCompatible) {
        for (uint32_t i = 0; i < count; ++i) {
            // Editor commands need the interactive target; other commands share the batch recorder.
            // 编辑器命令需要交互目标，其他命令共用批次录制器。
            if (commands[i].kind == CRIMSON_DRAW_EDITOR) {
                gpuCompatible = false;
                break;
            }
        }
    }
    const bool effectiveGpuRoute = sink.append != nullptr || gpuCompatible;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& c = commands[i];
        if (c.kind < CRIMSON_DRAW_TEXT_UTF8 || c.kind > CRIMSON_DRAW_KIND_MAX) return 0;
        if (!std::isfinite(c.left) || !std::isfinite(c.top) || !std::isfinite(c.right) ||
            !std::isfinite(c.bottom) || !std::isfinite(c.stroke_width) || !std::isfinite(c.radius) ||
            c.radius < 0.0f) return 0;
        // 以点集为几何的类型与没有包围框的状态类型不受宽高单调递增约束。
        // Kinds that take their geometry from a point set, and state kinds without a box, are exempt from the
        // increasing-width-and-height rule.
        const bool fromPoints = c.kind == CRIMSON_DRAW_PATH_FILL || c.kind == CRIMSON_DRAW_PATH_STROKE;
        const bool noBox = fromPoints || c.kind == CRIMSON_DRAW_LINE ||
            c.kind == CRIMSON_DRAW_STATE_TRANSFORM || c.kind == CRIMSON_DRAW_STATE_OPACITY ||
            c.kind == CRIMSON_DRAW_STATE_POP || c.kind == CRIMSON_DRAW_LAYER_END ||
            c.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN || c.kind == CRIMSON_DRAW_OFFSCREEN_END ||
            c.kind == CRIMSON_DRAW_MESH;
        if (!noBox && (c.right <= c.left || c.bottom <= c.top)) return 0;
        if ((c.kind == CRIMSON_DRAW_TEXT_UTF8 && !c.utf8) || (c.kind == CRIMSON_DRAW_TEXT_WIDE && !c.wide)) return 0;
        if (c.kind == CRIMSON_DRAW_BGRA) {
            if (!c.pixels || !c.pixel_width || !c.pixel_height || c.pixel_width * 4ull > c.stride ||
                uint64_t(c.stride) * c.pixel_height > c.byte_count) return 0;
            // 源矩形可以省略；给出时必须落在图内。
            // The source box may be omitted; when present it must stay inside the image.
            if (c.source_right > c.source_left || c.source_bottom > c.source_top) {
                if (c.source_left < 0.0f || c.source_top < 0.0f || c.source_right > float(c.pixel_width) ||
                    c.source_bottom > float(c.pixel_height)) return 0;
            }
        }
        if (c.kind == CRIMSON_DRAW_IMAGE) {
            // 常驻图像：标识必须在册，源矩形必须落在图内，不透明度必须有限且收敛。
            // A resident image needs a registered identity, a source box inside the image and a finite opacity.
            unsigned width = 0, height = 0;
            if (!ResidentImageSize(c.image_id, &width, &height)) return 0;
            if (!std::isfinite(c.image_opacity) || c.image_opacity < 0.0f || c.image_opacity > 1.0f) return 0;
            if (c.source_right > c.source_left || c.source_bottom > c.source_top) {
                if (c.source_left < 0.0f || c.source_top < 0.0f || c.source_right > float(width) ||
                    c.source_bottom > float(height)) return 0;
            }
        }
        if (c.kind == CRIMSON_DRAW_MESH) {
            if (!c.mesh_vertices || !c.mesh_indices || c.mesh_vertex_count < 3 ||
                c.mesh_vertex_count > CRIMSON_DRAW_MAX_PATH_POINTS || !c.mesh_index_count ||
                c.mesh_index_count % 3 || c.mesh_index_count > CRIMSON_DRAW_MAX_PATH_POINTS * 3u ||
                !c.pixels || !c.pixel_width || !c.pixel_height || uint64_t(c.pixel_width) * 4 > c.stride ||
                uint64_t(c.stride) * c.pixel_height > c.byte_count) return 0;
            for (uint32_t v = 0; v < c.mesh_vertex_count; ++v) {
                const auto& vertex = c.mesh_vertices[v];
                if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) ||
                    !std::isfinite(vertex.u) || !std::isfinite(vertex.v) ||
                    vertex.u < 0 || vertex.u > 1 || vertex.v < 0 || vertex.v > 1) return 0;
            }
            for (uint32_t index = 0; index < c.mesh_index_count; ++index)
                if (c.mesh_indices[index] >= c.mesh_vertex_count) return 0;
        }
        if (fromPoints && !ValidPathCommand(c)) return 0;
        if (c.kind == CRIMSON_DRAW_STATE_CLIP_PATH) {
            if (!c.path_points || c.path_point_count < 3 ||
                c.path_point_count > CRIMSON_DRAW_MAX_CLIP_PATH_POINTS) return 0;
            float left = c.path_points[0].x, right = left, top = c.path_points[0].y, bottom = top;
            float twiceArea = 0.0f;
            for (uint32_t point = 0; point < c.path_point_count; ++point) {
                const auto& vertex = c.path_points[point];
                if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y)) return 0;
                const auto& next = c.path_points[(point + 1) % c.path_point_count];
                twiceArea += vertex.x * next.y - vertex.y * next.x;
                left = (std::min)(left, vertex.x); right = (std::max)(right, vertex.x);
                top = (std::min)(top, vertex.y); bottom = (std::max)(bottom, vertex.y);
            }
            if (c.left > left || c.top > top || c.right < right || c.bottom < bottom ||
                !std::isfinite(twiceArea) || std::fabs(twiceArea) <= 1.0e-6f) return 0;
        }
        if (c.paint) {
            if (c.paint->struct_size < offsetof(CrimsonDrawPaint, blend_mode) + sizeof(c.paint->blend_mode))
                return 0;
            if (c.paint->blend_mode < CRIMSON_BLEND_NORMAL || c.paint->blend_mode > CRIMSON_BLEND_MAX) return 0;
            if (!effectiveGpuRoute && c.paint->blend_mode != CRIMSON_BLEND_NORMAL) return 0;
            if (CRIMSON_PAINT_HAS(c.paint, gradient_enabled) && c.paint->gradient_enabled) {
                const bool gradientShape = c.kind == CRIMSON_DRAW_LINE || c.kind == CRIMSON_DRAW_RECT ||
                    c.kind == CRIMSON_DRAW_ROUNDED_RECT || c.kind == CRIMSON_DRAW_FILL_RECT ||
                    c.kind == CRIMSON_DRAW_FILL_ROUNDED_RECT || c.kind == CRIMSON_DRAW_ELLIPSE ||
                    c.kind == CRIMSON_DRAW_FILL_ELLIPSE || c.kind == CRIMSON_DRAW_PATH_FILL ||
                    c.kind == CRIMSON_DRAW_PATH_STROKE;
                if (!effectiveGpuRoute || !gradientShape ||
                    c.paint->gradient_mode < CRIMSON_GRADIENT_AXIS ||
                    c.paint->gradient_mode > CRIMSON_GRADIENT_CONIC ||
                    c.paint->gradient_tiling < CRIMSON_GRADIENT_CLAMP ||
                    c.paint->gradient_tiling > CRIMSON_GRADIENT_MIRROR ||
                    !std::isfinite(c.paint->gradient_angle) ||
                    !std::isfinite(c.paint->gradient_repeat_scale) ||
                    c.paint->gradient_repeat_scale < 0.0f ||
                    !std::isfinite(c.paint->gradient_repeat_offset)) return 0;
            }
            if (c.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT) {
                if (c.paint->struct_size < offsetof(CrimsonDrawPaint, gradient_tiling) +
                                           sizeof(c.paint->gradient_tiling)) return 0;
                if (!effectiveGpuRoute && (c.paint->gradient_mode != CRIMSON_GRADIENT_AXIS ||
                                     c.paint->gradient_tiling != CRIMSON_GRADIENT_CLAMP)) return 0;
            }
        }
        if (c.kind == CRIMSON_DRAW_STATE_TRANSFORM) {
            for (int k = 0; k < 6; ++k)
                if (!std::isfinite(c.state[k])) return 0;
        }
        if (c.kind == CRIMSON_DRAW_STATE_OPACITY && !std::isfinite(c.state[0])) return 0;
        if (c.kind == CRIMSON_DRAW_EDITOR && !c.editor) return 0;
        if (c.kind == CRIMSON_DRAW_LAYER_BEGIN && !ValidLayerBegin(c)) return 0;
        if (c.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN) {
            // 命名离屏表面只在实例批次路线可用（直通目标在执行阶段按 OffscreenNeedsBatch 拒绝）；名称必须
            // 是可写表面，"@background" 只读，对它开始作用域拒绝整批。口径与 GpuDrawBatch::Valid 镜像。
            // Named offscreen surfaces exist only on the instance-batch route (the direct target refuses them at
            // execution time with OffscreenNeedsBatch); the name must be a writable surface, and "@background"
            // is read-only, so beginning a scope on it refuses the whole batch. Mirrors GpuDrawBatch::Valid.
            if (!c.paint || !CRIMSON_PAINT_HAS(c.paint, surface) ||
                !ValidWritableSurfaceName(c.paint->surface)) return 0;
        }
        if (c.kind == CRIMSON_DRAW_SURFACE_REGION) {
            if (!c.paint || !CRIMSON_PAINT_HAS(c.paint, surface)) return 0;
            const char* name = c.paint->surface;
            if (name && std::strcmp(name, cmm::rendering::kSurfaceBackground) == 0) {
                // 只读的 "@background" 采样游戏帧副本：Present 后端已把副本接进表面采样器（与图层底图
                // 同一份副本），这里按后端能力放行或拒绝整批，与注册路线共用同一个判断，因此计数与
                // 那一条日志在两条路径上都成立。其余后端没有可读副本，仍然整批拒绝。
                // The read-only "@background" samples the game-frame copy: the Present backend now wires the
                // copy into the surface sampler (the same copy as layer backdrops), so this route passes or
                // refuses the whole batch by backend capability, sharing the one check with the registration
                // route so the counter and the single log line hold on both paths. Other backends have no
                // readable copy and still refuse the whole batch.
                if (!HostOffersGameFrame(GameFrameCapability::SurfaceSampling)) return 0;
            } else if (!ValidWritableSurfaceName(name)) {
                return 0;
            }
            if (CRIMSON_PAINT_HAS(c.paint, surface_rotation) &&
                !std::isfinite(c.paint->surface_rotation)) return 0;
            if (CRIMSON_PAINT_HAS(c.paint, surface_source)) {
                for (int k = 0; k < 4; ++k)
                    if (!std::isfinite(c.paint->surface_source[k])) return 0;
            }
        }
    }
    // 畸形滤镜链降级：只在确有畸形时复制整批命令，把对应图层的 filter_count 清零，之后两条路线看到的
    // 是同一份命令。副本在同步提交期间有效，append 返回后即失效，与调用方借用的数组生命周期一致。
    // Malformed filter chains degrade here: the batch is copied only when a chain is actually malformed and the
    // affected layers get filter_count zeroed, so both routes then see the same commands. The copies live for the
    // synchronous submission only, matching the lifetime of the caller's borrowed arrays.
    std::vector<CrimsonDrawCommand> degradedCommands;
    std::vector<CrimsonDrawPaint> degradedPaints;
    std::vector<CrimsonLayerEffect> degradedLayers;
    const CrimsonDrawCommand* submitCommands = commands;
    unsigned malformedLayers = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (LayerFiltersMalformed(commands[i])) ++malformedLayers;
    if (malformedLayers) {
        degradedCommands.assign(commands, commands + count);
        // 先按数量预留，push_back 不会重分配，已存进命令副本里的 paint/layer 指针因此保持有效。
        // Reserved up front so push_back never reallocates and the paint/layer pointers already stored in the
        // command copies stay valid.
        degradedPaints.reserve(malformedLayers);
        degradedLayers.reserve(malformedLayers);
        submitCommands = degradedCommands.data();
        for (uint32_t i = 0; i < count; ++i) {
            auto& copy = degradedCommands[i];
            if (!LayerFiltersMalformed(copy)) continue;
            // 按调用方声明的 struct_size 拷贝，旧版较短的结构不会被越界读；未覆盖的字段取零值默认值。
            // Copy only up to the caller's declared struct_size, so an older, shorter struct is never read out of
            // bounds; fields it does not cover take zero defaults.
            CrimsonDrawPaint paintCopy{};
            std::memcpy(&paintCopy, copy.paint,
                        (std::min)(copy.paint->struct_size, static_cast<uint32_t>(sizeof(CrimsonDrawPaint))));
            CrimsonLayerEffect layerCopy{};
            std::memcpy(&layerCopy, copy.paint->layer,
                        (std::min)(copy.paint->layer->struct_size, static_cast<uint32_t>(sizeof(CrimsonLayerEffect))));
            degradedPaints.push_back(paintCopy);
            degradedLayers.push_back(layerCopy);
            degradedLayers.back().filter_count = 0;
            degradedLayers.back().filters = nullptr;
            degradedPaints.back().layer = &degradedLayers.back();
            copy.paint = &degradedPaints.back();
        }
        StateLogOnce(cmm::api::StateLogReason::LayerFiltersMalformed,
                     "Crimson Mod Menu: a layer filter chain was malformed (short struct_size, out-of-range edge, "
                     "null filters or more entries than CRIMSON_MAX_LAYER_FILTERS); the chain was dropped and the "
                     "layer drawn unfiltered, exactly as the instance batch does.");
    }
    // When delegating to the instance batch, validate by the GPU sink rules: the batch manages its own
    // clip/transform/opacity stacks and the API-side modDrawState is not updated.
    if (!ValidStateSequence(submitCommands, count, modDrawState.kinds, target != nullptr && !gpuCompatible,
                            target ? static_cast<unsigned>(target->ClipDepth()) : 0u, effectiveGpuRoute)) return 0;
    // GPU sink 目前只接受实例批次实际能表达的命令；不支持的命令在任何实例追加前整批拒绝。
    // The GPU sink accepts only commands the instance batch can express; unsupported commands reject atomically
    // before any instance is appended.
    if (sink.append) {
        // 常驻图像的像素由本适配器持有：接收器显式声明自己背后的实例批次，适配器只通过该字段挂提供者，
        // 绝不把 context 当成批次（context 可以是任意对象）。
        // The adapter owns the resident pixels: the sink declares its instance batch explicitly and the provider is
        // attached through that field only, never by treating context as a batch (context may be any object).
        if (sink.batch) {
            sink.batch->SetImageProvider(&cmm::api::LookupResidentImage, nullptr);
            sink.batch->SetImageRevisionProvider(&cmm::api::LookupResidentImageRevision, nullptr);
        } else if (ContainsResidentImage(submitCommands, count)) {
            // 没有实例批次就没有图集位置：整批失败并只记录一条，调用方据此回落到原始像素。
            // Without an instance batch there is no atlas room, so the batch fails with one recorded line and the
            // caller falls back to raw pixels.
            StateLogOnce(cmm::api::StateLogReason::ResidentImageNoBatch,
                         "CRIMSON_DRAW_IMAGE was refused: this drawing sink has no instance batch to hold the "
                         "resident image; fall back to CRIMSON_DRAW_BGRA");
            return 0;
        }
        const auto tag = cmm::api::activeSubmissionTag;
        if (sink.batch && (tag.modId || tag.layerId)) {
            sink.batch->SetSubmissionTag(tag.modId ? tag.modId : "", tag.layerId ? tag.layerId : "");
        }
        const int ok = sink.append(sink.context, submitCommands, count);
        if (sink.batch && (tag.modId || tag.layerId)) sink.batch->ClearSubmissionTag();
        return ok;
    }
    if (gpuCompatible) {
        // The direct target has an instance batch attached: delegate the whole batch so blend modes and
        // shape gradients are recorded exactly as the GPU sink route records them. The provider is the
        // API resident image lookup, the same one the sink.append branch installs.
        const auto tag = cmm::api::activeSubmissionTag;
        auto* batch = target->Batch();
        if (batch) batch->SetImageRevisionProvider(&cmm::api::LookupResidentImageRevision, nullptr);
        if (batch && (tag.modId || tag.layerId)) {
            batch->SetSubmissionTag(tag.modId ? tag.modId : "", tag.layerId ? tag.layerId : "");
        }
        const bool ok = target->SubmitWithProvider(submitCommands, count,
                                                   &cmm::api::LookupResidentImage, nullptr);
        if (batch) batch->SetImageRevisionProvider(nullptr, nullptr);
        if (batch && (tag.modId || tag.layerId)) batch->ClearSubmissionTag();
        return ok ? 1 : 0;
    }
    Microsoft::WRL::ComPtr<cmm::gfx::Brush> brush;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& c = submitCommands[i];
        const auto rect = cmm::gfx::MakeRect(c.left, c.top, c.right, c.bottom);
        const float w = c.right - c.left, h = c.bottom - c.top;
        const bool fromPoints = c.kind == CRIMSON_DRAW_PATH_FILL || c.kind == CRIMSON_DRAW_PATH_STROKE;
        // 状态与图层先处理：它们不改颜色，也不需要画刷。
        // State and layer kinds come first: they change no colour and need no brush.
        // 裁剪命令记录的状态标签必须与命令类型一致：跨批次深度校验按标签统计各种裁剪的深度。
        // The state tag a clip command records must match its command kind: cross-batch depth validation counts
        // each clip kind's depth by tag.
        if (c.kind == CRIMSON_DRAW_STATE_CLIP) {
            target->PushAxisAlignedClip(rect);
            StatePush(ModDrawState::Kind::Clip);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE) {
            if (!target->PushEllipseClip(rect)) return 0;
            StatePush(ModDrawState::Kind::EllipseClip);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_CLIP_PATH) {
            if (!target->PushPathClip(c.path_points, c.path_point_count, rect)) return 0;
            StatePush(ModDrawState::Kind::PathClip);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_TRANSFORM) {
            const cmm::gfx::Matrix matrix{c.state[0], c.state[1], c.state[2], c.state[3], c.state[4], c.state[5]};
            modDrawState.parents.push_back(modDrawState.transform);
            // 子变换先作用于几何，因此左乘当前变换。
            // The child transform applies to geometry first, so it multiplies in on the left.
            modDrawState.transform = matrix * modDrawState.transform;
            target->SetTransform(modDrawState.transform);
            StatePush(ModDrawState::Kind::Transform);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_OPACITY) {
            target->PushLayer(std::clamp(c.state[0], 0.0f, 1.0f));
            StatePush(ModDrawState::Kind::Opacity);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_POP) {
            StatePop(target);
            continue;
        }
        if (c.kind == CRIMSON_DRAW_LAYER_BEGIN) {
            const auto& layer = *c.paint->layer;
            const auto bounds = cmm::gfx::MakeRect(layer.left, layer.top, layer.right, layer.bottom);
            const float opacity = std::clamp(layer.opacity, 0.0f, 1.0f);
            // 带滤镜的图层把范围与滤镜一起交给绘制目标，由目标执行滤镜；取不到滤镜能力的后端按不带滤镜绘制，
            // 因此内容永远不会被跳过，整批也永远不会因为滤镜被拒绝。图层自己拥有边界，因此这里不再额外压裁剪，
            // 否则投影与模糊在边界外的部分会被裁掉。
            // A filtered layer hands its bounds and filters to the drawing target, which runs them; a backend without
            // filter support draws the layer unfiltered, so content is never skipped and the batch is never refused
            // over filters. The layer owns its bounds, so no extra clip is pushed here — that would crop the shadow
            // and blur outside them.
            // 声明游戏帧底图的图层也必须走离屏图层形状：底图只有铺进层目标才谈得上采样，裁剪加不透明度的旧
            // 形状没有离屏目标，声明会被静默丢掉。验证阶段已按后端能力放行或拒绝（与注册路线同一个判断），
            // 这里把声明原样交给绘制目标，取不到副本时由记录器按既有降级口径处理。
            // A layer declaring the game-frame backdrop must also take the offscreen layer shape: a backdrop only
            // exists once seeded into a layer target, and the old clip-plus-opacity shape has no offscreen target,
            // which would silently drop the declaration. Validation already passed or refused it by backend
            // capability (the same check the registration route uses); here the declaration goes to the drawing
            // target as-is, and the recorder degrades under the existing rule when no copy is available.
            const bool wantsGameFrame = layer.include_game_frame != 0;
            if ((layer.filter_count && layer.filters) || wantsGameFrame) {
                // paint.flags 位 1 要求后端无法执行滤镜时跳过该层；没有这一位就按不带滤镜绘制。
                // Bit 1 of paint.flags asks the backend to skip the layer when it cannot run the filters; without
                // that bit the layer is drawn unfiltered.
                const bool skip = c.paint && CRIMSON_PAINT_HAS(c.paint, flags) &&
                                  (c.paint->flags & CRIMSON_PAINT_LAYER_SKIP_FALLBACK);
                target->PushLayer(bounds, opacity, layer.filters, layer.filter_count,
                                  skip ? cmm::gfx::Surface::LayerFallback::Skip
                                       : cmm::gfx::Surface::LayerFallback::DrawUnfiltered,
                                  wantsGameFrame);
                StatePush(ModDrawState::Kind::FilteredLayer);
            } else {
                target->PushAxisAlignedClip(bounds);
                target->PushLayer(opacity);
                StatePush(ModDrawState::Kind::Layer);
            }
            continue;
        }
        if (c.kind == CRIMSON_DRAW_LAYER_END) {
            if (!StatePop(target)) return 0;
            continue;
        }
        if (c.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN || c.kind == CRIMSON_DRAW_OFFSCREEN_END ||
            c.kind == CRIMSON_DRAW_SURFACE_REGION) {
            StateLogOnce(cmm::api::StateLogReason::OffscreenNeedsBatch,
                         "Crimson Mod Menu: named offscreen surfaces need the instance batch; the batch was"
                         " rejected. Use the layer commands on this drawing target instead.");
            return 0;
        }
        if (c.kind == CRIMSON_DRAW_EDITOR) {
            const uint32_t drawn = cmm::ui::DrawTextEditor(c.editor, target, c.left, c.top, w, h, c.editor_style);
            if (!drawn) return 0;
            continue;
        }
        if (c.kind == CRIMSON_DRAW_TEXT_UTF8 || c.kind == CRIMSON_DRAW_TEXT_WIDE) {
            const int result = c.kind == CRIMSON_DRAW_TEXT_UTF8
                ? cmm::DrawTextUtf8Ex(target, c.utf8, c.left, c.top, w, h, c.text_style)
                : cmm::DrawTextWideEx(target, c.wide, c.left, c.top, w, h, c.text_style);
            if (!result) return 0;
            continue;
        }
        if (c.kind == CRIMSON_DRAW_BGRA) {
            Microsoft::WRL::ComPtr<cmm::gfx::Bitmap> bitmap;
            // 预乘 BGRA 像素直接注册为位图，随后按目标矩形绘制。
            // Premultiplied BGRA pixels register straight as a bitmap and are then drawn into the destination.
            if (!target->CreateBitmapFromPixels(c.pixels, c.pixel_width, c.pixel_height, c.stride, &bitmap)) return 0;
            const bool cropped = c.source_right > c.source_left && c.source_bottom > c.source_top;
            const auto source = cropped
                ? cmm::gfx::MakeRect(c.source_left, c.source_top, c.source_right, c.source_bottom)
                : cmm::gfx::MakeRect(0.0f, 0.0f, float(c.pixel_width), float(c.pixel_height));
            // tint.a 为零表示不着色，保持旧的整图绘制；非零时按乘算色绘制，alpha 就是图像不透明度。
            // A zero tint.a keeps the previous plain draw; otherwise the image is drawn with the multiply tint and
            // its alpha becomes the image opacity.
            if (c.tint.a) {
                const auto tint = cmm::gfx::MakeColor(c.tint.r / 255.f, c.tint.g / 255.f, c.tint.b / 255.f,
                                                      c.tint.a / 255.f);
                target->FillBitmap(bitmap.Get(), rect, source, tint);
            } else if (cropped) {
                target->DrawBitmap(bitmap.Get(), rect, source);
            } else {
                target->DrawBitmap(bitmap.Get(), rect);
            }
            continue;
        }
        if (c.kind == CRIMSON_DRAW_IMAGE) {
            // 常驻图像按标识取用：位图在首次绘制时创建并保留，之后每帧没有像素上传。
            // Resident images are taken by identity: the bitmap is created on the first draw and kept, so later
            // frames upload nothing.
            Microsoft::WRL::ComPtr<cmm::gfx::Bitmap> bitmap = ResidentBitmap(c.image_id, target);
            if (!bitmap) {
                StateLogOnce(cmm::api::StateLogReason::ResidentImageUnknownTarget,
                             "CRIMSON_DRAW_IMAGE was refused: the identity is unknown on this target; fall back to "
                             "CRIMSON_DRAW_BGRA or re-register with create_image");
                return 0;
            }
            const bool cropped = c.source_right > c.source_left && c.source_bottom > c.source_top;
            const auto source = cropped
                ? cmm::gfx::MakeRect(c.source_left, c.source_top, c.source_right, c.source_bottom)
                : cmm::gfx::MakeRect(0.0f, 0.0f, float(bitmap->GetWidth()), float(bitmap->GetHeight()));
            // tint.a 为零表示不着色；不透明度来自 image_opacity，并乘进着色 alpha。
            // A zero tint.a means no tint; the opacity comes from image_opacity and multiplies into the tint alpha.
            const float alpha = (c.tint.a ? c.tint.a / 255.0f : 1.0f) * std::clamp(c.image_opacity, 0.0f, 1.0f);
            if (c.tint.a || alpha < 1.0f) {
                const auto tint = cmm::gfx::MakeColor(c.tint.a ? c.tint.r / 255.0f : 1.0f,
                                                      c.tint.a ? c.tint.g / 255.0f : 1.0f,
                                                      c.tint.a ? c.tint.b / 255.0f : 1.0f, alpha);
                target->FillBitmap(bitmap.Get(), rect, source, tint);
            } else if (cropped) {
                target->DrawBitmap(bitmap.Get(), rect, source);
            } else {
                target->DrawBitmap(bitmap.Get(), rect);
            }
            continue;
        }
        if (c.kind == CRIMSON_DRAW_MESH) {
            // 网格走直通目标自己的三角形发射器：顶点按目标当前变换落到设备空间、不透明度折进逐角 alpha，
            // 之后与实例批次同一条 kind 8 发射，两条路线外观一致；发射失败与实例批次一样让整批返回 0。
            // Mesh takes the direct target's own triangle emitter: vertices land in device space through the
            // target's active transform, opacity folds into the per-corner alphas, and the same kind 8 emission
            // as the instance batch runs, so both routes look identical; an emission failure returns 0 for the
            // whole batch just like on the instance-batch route.
            if (!target->FillMesh(c)) return 0;
            continue;
        }
        const auto color = cmm::gfx::MakeColor(c.color.r / 255.f, c.color.g / 255.f, c.color.b / 255.f,
                                               c.color.a / 255.f);
        // 直接目标路径没有 GPU 实例批次，用等价的线性渐变画刷绘制双色矩形。
        // The direct-target path has no GPU instance batch, so draw the two-stop rectangle with a brush.
        if (c.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT) {
            const auto stop = [](CrimsonColorRGBA value) {
                return cmm::gfx::MakeColor(value.r / 255.f, value.g / 255.f, value.b / 255.f, value.a / 255.f);
            };
            Microsoft::WRL::ComPtr<cmm::gfx::Brush> gradient;
            const auto from = cmm::gfx::MakePoint(c.left, c.top);
            const auto to = c.gradient_vertical != 0.f ? cmm::gfx::MakePoint(c.left, c.bottom)
                                                       : cmm::gfx::MakePoint(c.right, c.top);
            if (!target->CreateLinearGradientBrush(stop(c.color), stop(c.color_secondary), from, to, &gradient))
                return 0;
            target->FillRectangle(rect, gradient.Get());
            continue;
        }
        if (!brush && FAILED(target->CreateSolidColorBrush(color, &brush))) return 0;
        brush->SetColor(color);
        // 路径类型在直通目标上映射到等价的多边形填充与折线描边，不再要求实例批次。
        // Path kinds map to the equivalent polygon fill and polyline stroke on the direct target instead of
        // requiring the instance batch.
        if (fromPoints) {
            std::vector<cmm::gfx::Point> points;
            points.reserve(c.path_point_count);
            for (uint32_t k = 0; k < c.path_point_count; ++k)
                points.push_back({c.path_points[k].x, c.path_points[k].y});
            if (c.kind == CRIMSON_DRAW_PATH_FILL) {
                target->FillPath(points.data(), c.path_point_count, brush.Get());
            } else {
                target->DrawPath(points.data(), c.path_point_count, brush.Get(),
                                 c.stroke_width > 0.0f ? c.stroke_width : 1.0f, false);
            }
            continue;
        }
        const auto round = cmm::gfx::MakeRoundedRect(rect, c.radius, c.radius);
        const auto ellipse = cmm::gfx::MakeEllipse(cmm::gfx::MakePoint(c.left + w * .5f, c.top + h * .5f),
                                                   w * .5f, h * .5f);
        const float stroke = c.stroke_width > 0 ? c.stroke_width : 1.f;
        switch (c.kind) {
        case CRIMSON_DRAW_LINE: target->DrawLine({c.left, c.top}, {c.right, c.bottom}, brush.Get(), stroke); break;
        case CRIMSON_DRAW_RECT: target->DrawRectangle(rect, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_RECT: target->FillRectangle(rect, brush.Get()); break;
        case CRIMSON_DRAW_ROUNDED_RECT: target->DrawRoundedRectangle(round, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_ROUNDED_RECT: target->FillRoundedRectangle(round, brush.Get()); break;
        case CRIMSON_DRAW_ELLIPSE: target->DrawEllipse(ellipse, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_ELLIPSE: target->FillEllipse(ellipse, brush.Get()); break;
        default: return 0;
        }
    }
    return 1;
}

int MeasureText(const char* utf8, const wchar_t* wide, const CrimsonDrawTextParams* params, float max_width,
                float max_height, CrimsonTextMetrics* out) {
    return cmm::api::Guarded("MeasureText", 0, [&] {
        if (!out) return 0;
        if (!utf8 && !wide) return 0;
        if (utf8 && wide) return 0;
        return utf8 ? cmm::MeasureTextUtf8Ex(utf8, params, max_width, max_height, out)
                    : cmm::MeasureTextWideEx(wide, params, max_width, max_height, out);
    });
}

const CrimsonModMenuApiV1 kApiV1 = {
    CRIMSON_MOD_MENU_API_VERSION_1,
    sizeof(CrimsonModMenuApiV1),
    &Register,
    &Unregister,
    &SetBindingFilter,
    &UpdateItem,
    &CreateTextEditor,
    &DestroyTextEditor,
    &DefaultTextEditorStyle,
    [](CrimsonTextEditorHandle, void*, float, float, float, float, const CrimsonTextEditorStyle*) -> uint32_t {
        return RetiredDraw<0>("draw_text_editor");
    },
    &GetTextEditorText,
    &SetTextEditorText,
    &FocusTextEditor,
    &UpdateTabContent,
    &SetSectionVisible,
    &OpenCustomPage,
    &CloseCustomPage,
    &GetVisibleItems,
    &IsMenuOpen,
    [](void*, const char*, float, float, float, float, const CrimsonDrawTextParams*) {
        return RetiredDraw<1>("draw_text_utf8");
    },
    [](void*, const wchar_t*, float, float, float, float, const CrimsonDrawTextParams*) {
        return RetiredDraw<2>("draw_text_wide");
    },
    &Refresh,
    &SetItemCallbacks,
    [](const char*, const char*, const CrimsonOverlayLayer*) { return RetiredDraw<3>("set_overlay_layer"); },
    &ShowDialog,
    &CloseDialog,
    &SetTabActions,
    &SetTabManaged,
    &SetItemPresentation,
    &SetItemIcon,
    &SetTableCellStyles,
    &CopyActiveLanguage,
    &OverlayState,
    [](wchar_t* family, uint32_t size, void** collection) {
        if (family && size)
            *family = 0;
        if (collection)
            *collection = nullptr;
        return RetiredDraw<4>("copy_game_font");
    },
    []() -> uint64_t { return RetiredDraw<5>("game_font_revision"); },
    &EnableHostPersistence,
    &GetStoredValue,
    &SetItemChart,
    &PushChartSample,
    &ShowToast,
    &CancelToast,
    [](const char* mod, const char* id, const CrimsonHotkeyListener* listener) {
        return cmm::api::Guarded("SetHotkeyListener",0,[&] { return mod && id && cmm::ModRegistry::Instance().SetHotkeyListener(mod,id,listener) ? 1 : 0; });
    },
    [](const char* mod, const char* id, int enabled) {
        return cmm::api::Guarded("SetHotkeyEnabled",0,[&] { return mod && id && cmm::ModRegistry::Instance().SetHotkeyEnabled(mod,id,enabled!=0) ? 1 : 0; });
    },
    [] { return int(cmm::audio::Available()); },
    [](uint32_t sound, float volume) { return int(cmm::audio::Play(sound, volume)); },
    [](const char* event, float volume) { return int(cmm::audio::PlayEvent(event, volume)); },
    &cmm::audio::EventName,
    [](const char* mod, CrimsonToastHandle handle, const CrimsonToast* toast) {
        return cmm::api::Guarded("UpdateToast",0,[&] { return mod && toast && cmm::ModRegistry::Instance().UpdateToast(mod,handle,toast) ? 1 : 0; });
    },
    [](const char* mod, CrimsonToastHandle handle) {
        return cmm::api::Guarded("DismissToast",0,[&] { return mod && cmm::ModRegistry::Instance().DismissToast(mod,handle) ? 1 : 0; });
    },
    &SetItemTooltip,
    &ShowKnowledgePopup,
    &SetItemRadial,
    [](const char* mod, const CrimsonInputDialogOptions* options) {
        return cmm::api::Guarded("ShowInputDialog", CrimsonDialogHandle{}, [&] {
            return mod && options ? cmm::ModRegistry::Instance().ShowInputDialog(mod, *options, false) : 0;
        });
    },
    [](const char* mod, const CrimsonInputDialogOptions* options) {
        return cmm::api::Guarded("ShowMultilineInputDialog", CrimsonDialogHandle{}, [&] {
            return mod && options ? cmm::ModRegistry::Instance().ShowInputDialog(mod, *options, true) : 0;
        });
    },
    [](const char* mod, const char* page, const CrimsonCustomPageOptions* options) {
        return cmm::api::Guarded("OpenCustomPageEx", 0, [&] {
            return mod && page && options && options->struct_size == sizeof(*options) &&
                cmm::ModRegistry::Instance().OpenCustomPage(mod, page, &options->callbacks, options->user_data, options->flags) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("IsModEnabled", -1, [&] {
            return mod && cmm::SafeModId(mod) ? (cmm::ModRegistry::Instance().IsModEnabled(mod) ? 1 : 0) : -1;
        });
    },
    [](const char* mod, CrimsonModEnabledChangedFn callback, void* user, uint32_t flags) {
        return cmm::api::Guarded("SetEnabledListener", 0, [&] {
            return mod && cmm::ModRegistry::Instance().SetModEnabledListener(mod, callback, user, flags) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonModDiscardChangesFn callback, void* user) {
        return cmm::api::Guarded("SetDiscardCallback", 0, [&] {
            return mod && cmm::ModRegistry::Instance().SetDiscardCallback(mod, callback, user) ? 1 : 0;
        });
    },
    &SetItemRadialOptions,
    &SetItemRadialState,
    [](const char* mod, const char* tab, CrimsonTabScrollMode mode, float offset) {
        return cmm::api::Guarded("ScrollTab", 0, [&] {
            return mod && tab && cmm::ModRegistry::Instance().ScrollTab(mod, tab, mode, offset) ? 1 : 0;
        });
    },
    [](const char* mod, const char* tab, CrimsonTabScrollState* state) {
        return cmm::api::Guarded("GetTabScroll", 0, [&] {
            return mod && tab && state && cmm::ModRegistry::Instance().GetTabScroll(mod, tab, *state) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonModLogConfig* config) {
        return cmm::api::Guarded("ConfigureModLog", 0, [&] {
            return mod && cmm::ModLogStore::Instance().Configure(mod, config) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonLogLevel level, const char* category, const char* message) {
        return cmm::api::Guarded("LogModMessage", 0, [&] {
            return mod && message && cmm::ModLogStore::Instance().Log(mod, level, category, message) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("FlushModLog", 0, [&] {
            return mod && cmm::ModLogStore::Instance().Flush(mod) ? 1 : 0;
        });
    },
    [](const char* mod, char* out_path, uint32_t capacity) {
        return cmm::api::Guarded("CopyModLogPath", uint32_t{0}, [&] {
            return mod ? cmm::ModLogStore::Instance().CopyLogPath(mod, out_path, capacity) : uint32_t{0};
        });
    },
    [](const char* module_name, CrimsonModuleInfo* out_info) {
        return cmm::api::Guarded("ScanModuleInfo", 0, [&] {
            return cmm::scanner::QueryModuleInfo(module_name, out_info) ? 1 : 0;
        });
    },
    [](const CrimsonScanRequest* request, CrimsonScanResult* out_result) {
        return cmm::api::Guarded("ScanPattern", 0, [&] {
            return cmm::scanner::ScanPattern(request, out_result) ? 1 : 0;
        });
    },
    [](const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result) {
        return cmm::api::Guarded("ScanResolve", 0, [&] {
            return cmm::scanner::ResolveAddress(request, out_result) ? 1 : 0;
        });
    },
    [](const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result) {
        return cmm::api::Guarded("ScanRttiVtable", 0, [&] {
            return cmm::scanner::FindRttiVtable(request, out_result) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonHookRequest* request) {
        return cmm::api::Guarded("InstallHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().Install(mod, request);
        });
    },
    [](const char* mod, const CrimsonHookRequest* requests, uint32_t count, CrimsonHookHandle* out_handles) {
        return cmm::api::Guarded("InstallHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallBatch(mod, requests, count, out_handles) ? 1 : 0;
        });
    },
    [](const char* mod, const char* module_name, const char* proc_name, const CrimsonHookRequest* request) {
        return cmm::api::Guarded("InstallExportHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallExport(mod, module_name, proc_name, request);
        });
    },
    [](const char* mod, const CrimsonRttiVtableRequest* rtti_req, const CrimsonHookRequest* hook_req,
       CrimsonRttiVtableResult* out_rtti) {
        return cmm::api::Guarded("InstallRttiVtableHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallRttiVtable(mod, rtti_req, hook_req, out_rtti);
        });
    },
    [](const char* mod, const CrimsonScanRequest* scan_req, const CrimsonHookRequest* hook_req,
       CrimsonScanResult* out_scan) {
        return cmm::api::Guarded("ScanAndInstallHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().ScanAndInstall(mod, scan_req, hook_req, out_scan);
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("EnableHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Enable(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("DisableHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Disable(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonHookHandle* handles, uint32_t count, int enabled) {
        return cmm::api::Guarded("SetHooksEnabled", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().SetBatchEnabled(mod, handles, count, enabled != 0) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle, int32_t new_priority) {
        return cmm::api::Guarded("SetHookPriority", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().SetPriority(mod, handle, new_priority) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("RemoveHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Remove(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("RemoveModHooks", 0, [&] {
            if (!mod || !cmm::SafeModId(mod)) return 0;
            return cmm::hook::ManagedHookManager::Instance().RemoveModHooks(mod) ? 1 : 0;
        });
    },
    [](CrimsonHookHandle handle, CrimsonHookInfo* out_info) {
        return cmm::api::Guarded("GetHookInfo", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().GetInfo(handle, out_info) ? 1 : 0;
        });
    },
    [](void* target, int is_vtable_slot, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total) {
        return cmm::api::Guarded("ListTargetHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().ListTargetHooks(target, is_vtable_slot != 0, out_infos, max_count, out_total) ? 1 : 0;
        });
    },
    [](const void* target, CrimsonDetourInfo* out_info) {
        return cmm::api::Guarded("InspectTargetDetour", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().InspectTargetDetour(target, out_info) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total) {
        return cmm::api::Guarded("ListModHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().ListModHooks(mod, out_infos, max_count, out_total) ? 1 : 0;
        });
    },
    [](CrimsonHookDiagnostics* out_diag) {
        return cmm::api::Guarded("GetHookDiagnostics", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().GetDiagnostics(out_diag) ? 1 : 0;
        });
    },
    // 已移除的帧信息查询：槽位恒返回 0，只为保持后续成员偏移不变
    // Retired frame-info query: the slot always returns 0 only so later members keep their offsets
    &GetOverlayFrameInfo,
    &GetModDataDir,
    &GetModFilePath,
    &FileOpen,
    &FileRead,
    &FileWrite,
    &FileSeek,
    &FileSize,
    &FileFlush,
    &FileClose,
    &FileReplace,
    &FileDelete,
    &FileExists,
    &FileImportLegacy,
    [](const char* mod, const char* source, const char* target, int overwrite) {
        return cmm::api::Guarded("FileCopy", 0, [&] { return mod && cmm::ModFileCopy(mod, source, target, overwrite != 0) ? 1 : 0; });
    },
    [](const void* data, uint32_t bytes) {
        return cmm::api::Guarded("IniParse", CrimsonIniHandle{0}, [&] { return cmm::ModIniParse(data, bytes); });
    },
    [](CrimsonIniHandle handle) {
        cmm::api::Guarded("IniRelease", 0, [&] { cmm::ModIniRelease(handle); return 1; });
    },
    [](CrimsonIniHandle handle, const char* section, const char* key, char* output, uint32_t capacity) {
        return cmm::api::Guarded("IniGet", int64_t{-1}, [&] { return cmm::ModIniGet(handle, section, key, output, capacity); });
    },
    [](CrimsonIniHandle handle, CrimsonIniVisitFn visit, void* context) {
        return cmm::api::Guarded("IniVisit", 0, [&] { return cmm::ModIniVisit(handle, visit, context); });
    },
    [](CrimsonIniHandle handle, const char* section, const char* key, const char* value) {
        return cmm::api::Guarded("IniSet", 0, [&] { return cmm::ModIniSet(handle, section, key, value); });
    },
    [](CrimsonIniHandle handle, const char* text, uint32_t bytes) {
        return cmm::api::Guarded("IniAppend", 0, [&] { return cmm::ModIniAppend(handle, text, bytes); });
    },
    [](CrimsonIniHandle handle, char* output, uint32_t capacity) {
        return cmm::api::Guarded("IniCopyText", int64_t{-1}, [&] { return cmm::ModIniCopyText(handle, output, capacity); });
    },
    [](const char* mod, const char* relative, const char* defaults, uint32_t bytes, CrimsonIniUpdateFn update,
       void* context) {
        return cmm::api::Guarded("IniUpdate", 0, [&] { return mod ? cmm::ModIniUpdate(mod, relative, defaults, bytes, update, context) : 0; });
    },
    [](const void* pointer, size_t bytes) { return cmm::scanner::IsReadableMemory(pointer, bytes) ? 1 : 0; },
    [](const void* pointer) { return cmm::scanner::IsExecutableMemory(pointer) ? 1 : 0; },
    [](const char* mod, const char* name, uint32_t maximum, char* output, uint32_t capacity, uint32_t* bytes,
       uint64_t* revision) {
        return cmm::api::Guarded("ReadModLog", 0, [&] { return cmm::ModLogStore::Instance().Read(mod, name, maximum, output, capacity, bytes, revision); });
    },
    [](const char* mod, CrimsonModLogVisitFn visitor, void* context) {
        return cmm::api::Guarded("VisitModLogs", 0, [&] { return cmm::ModLogStore::Instance().Visit(mod, visitor, context); });
    },
    // 与表内其他入口一致走异常屏障：底层实现今天不抛，但 C ABI 边界不允许异常越过。
    // Through the same exception barrier as every other table entry: the implementations do not throw today, but
    // no exception may cross the C ABI boundary.
    [](uint32_t virtual_key) {
        return cmm::api::Guarded("ReadKeyDown", 0, [&] { return cmm::OverlayInput::ReadKeyDown(virtual_key); });
    },
    [](uint32_t controller_index, CrimsonGamepadState* state) {
        return cmm::api::Guarded("ReadGamepad", 0, [&] { return cmm::OverlayInput::ReadGamepad(controller_index, state); });
    },
    [](const void* address, CrimsonMemoryRegion* region) {
        return cmm::scanner::QueryMemoryRegion(address, region) ? 1 : 0;
    },
    [](const void* source, void* destination, size_t bytes) {
        return cmm::scanner::ReadMemory(source, destination, bytes) ? 1 : 0;
    },
    [](const char* mod, int32_t hookId, void* callback, uint32_t threadId) -> void* {
        return cmm::api::Guarded("InstallWindowsHook", static_cast<void*>(nullptr), [&] {
            return mod ? cmm::hook::ManagedHookManager::Instance().InstallWindowsHook(mod, hookId, callback, threadId) : nullptr;
        });
    },
    [](const char* mod, void* handle) {
        return cmm::api::Guarded("RemoveWindowsHook", 0, [&] {
            return mod && cmm::hook::ManagedHookManager::Instance().RemoveWindowsHook(mod, handle) ? 1 : 0;
        });
    },
    [](const char* module, CrimsonImportVisitFn visitor, void* context) {
        return cmm::api::Guarded("ScanImports", 0, [&] { return cmm::scanner::VisitImports(module, visitor, context) ? 1 : 0; });
    },
    [](const char* module) {
        return cmm::api::Guarded("PrepareHookMemory", 0, [&] { return cmm::hook::PrepareModuleHookMemory(module) ? 1 : 0; });
    },
    []() { return cmm::Overlay::Instance().GetOverlayBackend(); },
    &SetModKeyHints,
    [](const char* mod, const char* tab, const char* item, CrimsonFunctionIcon icon) {
        return cmm::api::Guarded("SetItemFunctionIcon", 0, [&] {
            return mod && tab && item && cmm::ModRegistry::Instance().SetItemIcon(mod, tab, item, nullptr, icon) ? 1 : 0;
        });
    },
    &cmm::ModRegistry::ReportSaveFailure,
    // 输入捕获沿用宿主热键隔离边界，覆盖主菜单、轮盘、独立弹窗与关闭过渡。
    // Input capture reuses the host hotkey isolation boundary, covering the main menu, the radial, standalone dialogs and close transitions.
    [] {
        return cmm::api::Guarded("IsInputCaptured", 0, [] { return cmm::Overlay::Instance().BlocksModHotkeys() ? 1 : 0; });
    },
    [](const CrimsonModRegistration* reg, uint64_t owner) {
        return cmm::api::Guarded("RegisterModOwned", uint64_t{}, [&]() -> uint64_t {
            if (!cmm::ModRegistry::Instance().RegisterMod(reg, &owner)) return 0;
            cmm::LogInfo("Registered mod id='%s'", reg->mod_id);
            return owner;
        });
    },
    [](const char* mod, uint64_t owner) { return owner ? UnregisterRegistration(mod, owner) : 0; },
    [](const char* mod, const char* page, const CrimsonCustomPageOptions* options,
       const CrimsonCallbackLifetime* lifetime) {
        return cmm::api::Guarded("OpenCustomPageOwned", 0, [&] {
            if (!mod || !page || !options || options->struct_size != sizeof(*options)) return 0;
            auto data = RetainCallbackData(options->user_data, lifetime);
            return data && cmm::ModRegistry::Instance().OpenCustomPage(
                mod, page, &options->callbacks, options->user_data, options->flags, std::move(data)) ? 1 : 0;
        });
    },
    [](const char*, const char*, const CrimsonOverlayLayer*, const CrimsonCallbackLifetime*) {
        return RetiredDraw<6>("set_overlay_layer_owned");
    },
    [](const CrimsonDrawCommand* commands, uint32_t count) {
        return cmm::api::Guarded("SubmitDrawCommands", 0, [&] { return SubmitDrawCommands(commands, count); });
    },
    [](CrimsonTextEditorHandle editor, float x, float y, float width, float height,
       const CrimsonTextEditorStyle* style) {
        return cmm::api::Guarded("DrawEditor", uint32_t{}, [&] {
            return cmm::api::drawTarget ? cmm::ui::DrawTextEditor(editor, cmm::api::drawTarget, x, y, width, height, style) : 0u;
        });
    },
    [](CrimsonFontInfo* info) {
        return cmm::api::Guarded("GetFontInfo", 0, [&] {
            if (!info || info->struct_size < sizeof(*info)) return 0;
            auto& fonts = cmm::FontLoader::Instance();
            const auto revision = fonts.GameFontRevision();
            const auto family = fonts.ResolveFontFamilyForLanguage(cmm::I18nManager::Instance().GetActiveLanguage());
            if (family.empty() || family.size() >= std::size(info->family) || revision != fonts.GameFontRevision()) return 0;
            info->revision = revision;
            std::copy_n(family.c_str(), family.size() + 1, info->family);
            return 1;
        });
    },
    [](const char* mod, const char* id, const CrimsonDrawLayer* config) {
        return cmm::api::Guarded("SetDrawLayer", 0, [&] {
            if (!mod || !id) return 0;
            auto& registry = cmm::ModRegistry::Instance();
            if (!config) return registry.UnregisterOverlayLayer(mod, id) ? 1 : 0;
            if (config->struct_size < sizeof(*config)) return 0;
            const auto& layer = config->layer;
            const bool content = (layer.fields & CRIMSON_OVERLAY_CONTENT) != 0;
            // 同一内容图层可以同时更新游戏帧并绘制叠加命令；至少要提供一个内容回调。
            // One content layer may update the game frame and draw overlay commands; it must provide at least one content callback.
            if (content && !config->present && !layer.on_render) return 0;
            if (!content && (config->present || config->lifetime)) return 0;
            // 图层自己声明需要游戏画面时，后端给不出就拒绝注册，调用方据此走回退；
            // 拒绝发生在保留生命周期引用之前。Present 后端已能提供图层底图，这里放行。
            // A layer that declares the game frame is refused when this backend cannot supply one, so the
            // caller takes its fallback; the refusal happens before any lifetime reference is retained. The
            // Present backend can supply layer backdrops now, so this passes there.
            if ((layer.fields & CRIMSON_OVERLAY_GAME_FRAME) &&
                !HostOffersGameFrame(GameFrameCapability::LayerBackdrop)) return 0;
            std::shared_ptr<void> data;
            if (config->lifetime) {
                data = RetainCallbackData(layer.user_data, config->lifetime);
                if (!data) return 0;
            }
            return registry.SetOverlayLayer(mod, id, &layer, std::move(data), config->present) ? 1 : 0;
        });
    },
    &MeasureText,
    &CreateImage,
    &DestroyImage,
    // 输出色彩空间查询：数据来自呈现后端发布的标量（色彩模式、参考白、绑定色彩空间），
    // 不触碰正在重建的 GPU 资源；后端未绑定时色彩空间报告为 0xFFFFFFFF（未知）。
    // Output color space query: reads only the scalars published by the present backend (color mode,
    // reference white, bound color space), never GPU resources being rebuilt; an unbound backend
    // reports the color space as 0xFFFFFFFF (unknown).
    [](CrimsonOutputColorInfo* info) {
        return cmm::api::Guarded("GetOutputColorInfo", 0, [&] {
            if (!info || info->struct_size < sizeof(*info)) return 0;
            auto& present = cmm::hook::DxgiPresentHookEngine::Instance();
            info->hdr_mode = static_cast<uint32_t>(present.GetColorMode());
            info->paper_white_nits = present.GetPaperWhiteNits();
            const int colorSpace = present.GetBoundColorSpace();
            info->color_space = colorSpace < 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(colorSpace);
            return 1;
        });
    },
    // 帧号计数器：只读取呈现钩子发布的原子计数，不触碰 GPU 资源，可在任意线程调用。
    // Frame counter: reads only the atomic published by the present hook, never GPU resources; callable from any thread.
    &GetFrameCounter,
    [](const char* mod, const char* tab, const CrimsonCustomPageOptions* options) {
        return cmm::api::Guarded("SetTabCustomPage", 0, [&] {
            return mod && tab && cmm::ModRegistry::Instance().SetTabCustomPage(mod, tab, options) ? 1 : 0;
        });
    },
    [](const char* mod, const char* page, const CrimsonCustomPageOptions* options) {
        return cmm::api::Guarded("SetModCustomPage", 0, [&] {
            return mod && cmm::ModRegistry::Instance().SetModCustomPage(mod, page ? page : "", options) ? 1 : 0;
        });
    },
    [](const char* mod, const char* tab, const char* item, float left, float top, float right, float bottom,
       const CrimsonControlDrawOptions* options) -> uint32_t {
        return cmm::api::Guarded("DrawControl", 0u, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedControl(mod, tab, item, left, top, right, bottom, options);
        });
    },
    [](const char* mod, const char* tab, const char* item) {
        return cmm::api::Guarded("FocusControl", 0, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->FocusEmbeddedControl(mod, tab, item) ? 1 : 0;
        });
    },
    [](CrimsonThemePalette* out_palette) {
        return cmm::api::Guarded("GetThemePalette", 0, [&] {
            if (!out_palette || out_palette->struct_size < sizeof(*out_palette)) return 0;
            cmm::ui::FillThemePalette(cmm::ui::UiController::SharedTheme(), *out_palette);
            return 1;
        });
    },
    [](float left, float top, float right, float bottom, const CrimsonKeyguideDrawOptions* options) -> uint32_t {
        return cmm::api::Guarded("DrawKeyguide", 0u, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedKeyguide(left, top, right, bottom, options);
        });
    },
    [](float left, float top, float right, float bottom, const CrimsonScrollbarDrawOptions* options,
       float* out_new_offset) -> uint32_t {
        return cmm::api::Guarded("DrawScrollbar", 0u, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedScrollbar(left, top, right, bottom, options, out_new_offset);
        });
    },
    [](float left, float top, float right, float bottom, const CrimsonTabBarDrawOptions* options,
       uint32_t* out_new_index) -> uint32_t {
        return cmm::api::Guarded("DrawTabBar", 0u, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedTabBar(left, top, right, bottom, options, out_new_index);
        });
    },
    [](float left, float top, float right, float bottom,
       const CrimsonSectionHeaderDrawOptions* options) -> uint32_t {
        return cmm::api::Guarded("DrawSectionHeader", 0u, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedSectionHeader(left, top, right, bottom, options);
        });
    },
    [](float left, float top, float right, float bottom, float opacity) -> int {
        return cmm::api::Guarded("DrawPanelSheet", 0, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->DrawEmbeddedPanelSheet(left, top, right, bottom, opacity) ? 1 : 0;
        });
    },
    [](float left, float top, float right, float bottom, const CrimsonScrollbarDrawOptions* options,
       float* out_new_offset) -> int {
        return cmm::api::Guarded("BeginScrollArea", 0, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            return ctrl->BeginEmbeddedScrollArea(left, top, right, bottom, options, out_new_offset) ? 1 : 0;
        });
    },
    []() {
        cmm::api::Guarded("EndScrollArea", 0, [&] {
            auto* ctrl = cmm::ui::UiController::ActiveRenderController();
            if (!ctrl) ctrl = &cmm::OverlayRenderer::Instance().Controller();
            ctrl->EndEmbeddedScrollArea();
            return 1;
        });
    },
    &UpdateImage,
    [](CrimsonFontSizeInfo* out_info) -> int {
        return cmm::api::Guarded("GetFontSizeInfo", 0, [&] {
            if (!out_info || out_info->struct_size < sizeof(*out_info)) return 0;
            int minSize = 15;
            bool follow = true;
            int gameMinSize = 15;
            cmm::GetFontSizeSnapshot(&minSize, &follow, &gameMinSize);
            out_info->min_font_size = minSize;
            out_info->follow_game_font_size = follow ? 1 : 0;
            out_info->game_min_font_size = gameMinSize;
            return 1;
        });
    },
    [](const char* mod_id, const CrimsonScreenshotRequest* request) -> int {
        return cmm::api::Guarded("RequestScreenshot", 0, [&] {
            if (!mod_id || !*mod_id || !request)
                return 0;
            if (!cmm::ModRegistry::Instance().HasMod(mod_id))
                return 0;
            return cmm::hook::FrameCaptureService::Instance().RequestScreenshot(mod_id, *request) ? 1 : 0;
        });
    },
    [](const char* mod_id, const char* stream_id, const CrimsonFrameStreamConfig* config) -> int {
        return cmm::api::Guarded("SetFrameStream", 0, [&] {
            if (!mod_id || !*mod_id || !stream_id || !*stream_id)
                return 0;
            if (config && !cmm::ModRegistry::Instance().HasMod(mod_id))
                return 0;
            return cmm::hook::FrameCaptureService::Instance().SetFrameStream(mod_id, stream_id, config) ? 1 : 0;
        });
    },
    [](const char* mod, void* texture, void* fence, uint64_t value) -> int {
        return cmm::api::Guarded("SetPageTexture", 0, [&] {
            auto& registry = cmm::ModRegistry::Instance();
            if (!texture)
                return registry.SetPageTexture(mod, {}) ? 1 : 0;
            auto* image = static_cast<ID3D12Resource*>(texture);
            auto* release = static_cast<ID3D12Fence*>(fence);
            if (!mod || !release || value == UINT64_MAX || release->GetCompletedValue() >= value)
                return 0;
            const auto d = image->GetDesc();
            if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.MipLevels != 1 || d.DepthOrArraySize != 1 ||
                d.SampleDesc.Count != 1)
                return 0;
            auto next = std::make_shared<cmm::hook::StreamPreview>();
            next->texture = image;
            next->release = release;
            next->value = value;
            if (registry.SetPageTexture(mod, next))
                return 1;
            next->release.Reset();
            return 0;
        });
    },
    [](const char* mod, const char* layer, int exclude) -> int {
        return cmm::api::Guarded("SetCaptureExclusion", 0, [&] {
            return cmm::ModRegistry::Instance().SetCaptureExclusion(mod, layer, exclude != 0) ? 1 : 0;
        });
    },
    [](const char* mod, void* texture, const CrimsonDrawCommand* commands, uint32_t count) -> int {
        return cmm::api::Guarded("DrawToTexture11", 0, [&] {
            // 独立工作线程使用自己的字体面和图集，不与游戏线程并发栅格化同一字体面。
            // Use worker-local faces and atlases to avoid concurrent rasterization on the game's faces.
            struct Canvas {
                cmm::FontStackCache fonts;
                Microsoft::WRL::ComPtr<ID3D11Device> device;
                cmm::rendering::GpuDrawBatch batch;
                cmm::rendering::GpuDraw11 renderer;
            };
            static thread_local std::unique_ptr<Canvas> canvas;
            if (!mod || !*mod)
                return 0;
            if (!texture && !commands && !count) {
                canvas.reset();
                return 1;
            }
            if (!texture || !commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS || cmm::api::drawTarget ||
                cmm::api::drawSink.append || !cmm::ModRegistry::Instance().HasMod(mod))
                return 0;
            for (uint32_t i = 0; i < count; ++i)
                if (commands[i].kind == CRIMSON_DRAW_EDITOR)
                    return 0;
            auto* image = static_cast<ID3D11Texture2D*>(texture);
            D3D11_TEXTURE2D_DESC desc{};
            image->GetDesc(&desc);
            if (desc.ArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
                !(desc.BindFlags & D3D11_BIND_RENDER_TARGET) ||
                (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM))
                return 0;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            image->GetDevice(&device);
            if (!canvas || canvas->device != device) {
                auto fresh = std::make_unique<Canvas>();
                fresh->device = device;
                if (!fresh->renderer.Initialize(device.Get()))
                    return 0;
                canvas = std::move(fresh);
            }
            auto stack = canvas->fonts.Get(cmm::I18nManager::Instance().GetActiveLanguage());
            if (!stack || !stack->Size())
                return 0;
            auto& batch = canvas->batch;
            batch.Begin(stack->Font(0));
            batch.SetFonts(stack.get());
            cmm::gfx::Surface surface;
            surface.Attach(&batch, stack.get(), desc.Width, desc.Height);
            {
                cmm::api::DrawScope scope(&surface);
                if (!SubmitDrawCommands(commands, count))
                    return 0;
            }
            surface.Detach();
            if (!batch.AcceptedAll() || batch.GameFrameRequested())
                return 0;
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
            if (FAILED(device->CreateRenderTargetView(image, nullptr, &target)))
                return 0;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            device->GetImmediateContext(&context);
            context->ClearState();
            const bool ok = canvas->renderer.Record(context.Get(), target.Get(), desc.Width, desc.Height, batch);
            context->ClearState();
            return ok ? 1 : 0;
        });
    },
    [](const char* mod, float x, float y) -> int {
        return cmm::api::Guarded("ForwardPreviewClick", 0, [&] {
            if (!mod || !cmm::ModRegistry::ConsumePreviewClick(mod)) return 0;
            return cmm::OverlayInput::Instance().ForwardPreviewClick(x,y) ? 1 : 0;
        });
    },
};
}

namespace cmm::api {
// 实例批次的提供者：把常驻图像标识映射到像素、尺寸、行距与版本。像素不可变，版本固定为 1，
// 因此同一标识在批次图集里只登记一次，之后每帧不再上传。
// The instance batch's provider maps a resident identity to pixels, size, stride and revision. The pixels are
// immutable and the revision is fixed at 1, so an identity registers once in the batch atlas and is not uploaded
// again on later frames.
bool LookupResidentImage(void* context, std::uint64_t image_id, const std::uint8_t** pixels, unsigned* width,
                         unsigned* height, unsigned* stride, std::uint64_t* revision) noexcept {
    (void)context;
    if (!image_id || !pixels || !width || !height || !stride || !revision) return false;
    std::lock_guard<std::mutex> lock(residentImageMutex);
    const auto found = residentImages.find(image_id);
    if (found == residentImages.end()) {
        // 一处明确的错误：整批随之中止，不会画出半张图，也不会每帧重复记录。
        // One explicit error: the batch stops there, nothing is half drawn and the line is not repeated per frame.
        StateLogOnce(cmm::api::StateLogReason::ResidentImageUnknownProvider,
                     "CRIMSON_DRAW_IMAGE was refused: the identity is not registered on this host; fall back to "
                     "CRIMSON_DRAW_BGRA or register it with create_image");
        return false;
    }
    const auto& entry = found->second;
    // 把本次查询的像素所有权留在当前线程，见 retainedLookupPixels 的说明。
    // Keep this lookup's pixel ownership on the current thread, see the note on retainedLookupPixels.
    retainedLookupPixels = entry.pixels;
    *pixels = retainedLookupPixels->data();
    *width = entry.width;
    *height = entry.height;
    *stride = entry.width * 4u;
    *revision = entry.revision;
    return true;
}

std::uint64_t LookupResidentImageRevision(void* context, std::uint64_t image_id) noexcept {
    (void)context;
    if (!image_id) return 0;
    std::lock_guard<std::mutex> lock(residentImageMutex);
    const auto found = residentImages.find(image_id);
    return found == residentImages.end() ? 0 : found->second.revision;
}

int CopyV1(void* out_api, std::uint32_t out_size) {
    if (!out_api || out_size < CRIMSON_MOD_MENU_API_V1_BASE_SIZE ||
        (out_size < sizeof(kApiV1) && (out_size - CRIMSON_MOD_MENU_API_V1_BASE_SIZE) % sizeof(void*) != 0)) return 0;
    auto copy = kApiV1;
    copy.struct_size = static_cast<uint32_t>(std::min<size_t>(out_size, sizeof(copy)));
    std::memcpy(out_api, &copy, copy.struct_size);
    return 1;
}
}
