// 模组启停：玩家在模组列表中的统一开关、持久化选择与模组通知；模组回调永远在注册表锁外执行。
// Mod enable state: the player's central switch in the mod list, persisted choices and mod notification; mod callbacks always run outside registry locks.
#include "cmm_control_values.h"
#include "cmm_registry.h"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_callback_watchdog.h"
#include "../core/cmm_config.h"
#include "../core/cmm_log.h"

#include <windows.h>
#include <algorithm>
#include <utility>

namespace cmm {
namespace {
// 宿主自身的模组 ID，不能被禁用。
// The host's own mod ID, which cannot be disabled.
constexpr const char* kHostModId = "CDModMenu";

// SEH 隔离在叶函数中，外层看门狗负责耗时观测。
// Isolate SEH in a leaf function; the outer watchdog observes callback duration.
void SafeInvokeEnabledChanged(CrimsonModEnabledChangedFn fn, void* user_data, int enabled) noexcept {
    if (!fn) return;
    __try { fn(user_data, enabled); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_enabled_changed raised an exception");
    }
}
}

bool ModRegistry::CanDisableMod(const std::string& mod_id) {
    return SafeModId(mod_id) && mod_id != kHostModId;
}

bool ModRegistry::ModDisabledLocked(const std::string& mod_id) const {
    const auto mod = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; });
    return mod != m_mods.end() && !mod->enabled;
}

bool ModRegistry::IsModEnabled(const std::string& mod_id) const {
    if (!CanDisableMod(mod_id)) return true;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& mod : m_mods) if (mod.mod_id == mod_id) return mod.enabled;
    }
    return HostConfigStore::Instance().IsModEnabled(mod_id);
}

bool ModRegistry::SetModEnabled(const std::string& mod_id, bool enabled) {
    if (!CanDisableMod(mod_id)) return false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; })) return false;
    }
    // 选择先落入宿主配置，重启后仍然有效；磁盘写入由后台线程完成。
    // Store the choice in the host config first so it survives restarts; the background thread performs the disk write.
    auto& config = HostConfigStore::Instance();
    if (config.IsModEnabled(mod_id) != enabled) {
        config.UpdateModEnabled(mod_id, enabled);
        config.RequestAsyncSave();
    }
    ApplyModEnabled(mod_id, enabled, true);
    return true;
}

bool ModRegistry::ApplyModEnabled(const std::string& mod_id, bool enabled, bool player_toggle) {
    // 文案在加锁前取得，避免在注册表锁内访问其他子系统。
    // Fetch texts before locking so no other subsystem is entered under the registry lock.
    auto& i18n = I18nManager::Instance();
    const std::string title = i18n.GetText("cmm_restart_title", "Restart Required");
    const std::string message = i18n.GetText("cmm_restart_mod_toggle",
        "The change to this mod's enabled state will take effect after restarting the game.");
    const std::string close = i18n.GetText("cmm_key_close", "Close");
    CrimsonModEnabledChangedFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> module;
    {
        std::lock_guard serial(m_hotkey_mutex);
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto mod = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; });
        if (mod == m_mods.end()) return false;
        ++m_revision;
        if (player_toggle && mod->enable_requires_restart) {
            // 需要重启的模组保持当前生效状态；每个模组最多排队一条重启提示。
            // Restart-only mods keep their effective state; queue at most one restart notice per mod.
            if (enabled != mod->enabled && m_next_dialog && std::none_of(m_dialogs.begin(), m_dialogs.end(), [&](const auto& dialog) {
                return dialog->restart_notice && dialog->mod_id == mod_id;
            })) {
                auto notice = std::make_shared<DialogRequest>();
                notice->mod_id = mod_id;
                notice->restart_notice = true;
                notice->title = title;
                notice->message = (mod->mod_name.empty() ? mod->mod_id : mod->mod_name) + "\n\n" + message;
                notice->yes_text = close;
                notice->handle = m_next_dialog++;
                m_dialogs.push_back(std::move(notice));
            }
            return false;
        }
        if (mod->enabled == enabled) return false;
        mod->enabled = enabled;
        fn = mod->on_enabled_changed;
        user_data = mod->enabled_user_data;
        module = mod->enabledCallbackModule;
        // 重新启用后须先松开再按下热键，避免按住的键立即触发。
        // After re-enabling, hotkeys need a fresh press so a held key does not fire immediately.
        for (auto& entry : m_hotkeys) {
            if (entry.second->mod_id != mod_id) continue;
            for (auto& binding : entry.second->bindings) binding.armed.fill(false);
        }
        if (!enabled) {
            // 禁用时取消该模组排队的弹窗，结果回调在渲染线程以取消结果送达。
            // Disabling cancels the mod's queued dialogs; their result callbacks receive a cancelled result on the render thread.
            for (auto it = m_dialogs.begin(); it != m_dialogs.end();) {
                if ((*it)->mod_id == mod_id && !(*it)->restart_notice) {
                    m_dialog_results.emplace_back(*it, CRIMSON_DIALOG_CANCELLED);
                    it = m_dialogs.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    if (!enabled) CloseCustomPage(mod_id);
    if (fn) InvokeModCallback(mod_id, "on_enabled_changed", SafeInvokeEnabledChanged, fn, user_data, enabled ? 1 : 0);
    LogInfo("Mod %s %s", mod_id.c_str(), enabled ? "enabled" : "disabled");
    return true;
}

bool ModRegistry::SetModEnabledListener(const std::string& mod_id, CrimsonModEnabledChangedFn fn, void* user_data, std::uint32_t flags) {
    if (!SafeModId(mod_id) || (flags & ~static_cast<std::uint32_t>(CRIMSON_MOD_ENABLE_REQUIRES_RESTART))) return false;
    // 持有回调所在模块，锁外调用期间模组卸载也不会使代码失效。
    // Retain the callback's module so unloading cannot invalidate code during an unlocked call.
    std::shared_ptr<void> module;
    if (fn) {
        HMODULE handle = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(fn), &handle)) return false;
        module = {handle, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); }};
    }
    std::shared_ptr<void> previous;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto mod = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; });
        if (mod == m_mods.end()) return false;
        mod->on_enabled_changed = fn;
        mod->enabled_user_data = fn ? user_data : nullptr;
        previous = std::exchange(mod->enabledCallbackModule, std::move(module));
        mod->enable_requires_restart = (flags & CRIMSON_MOD_ENABLE_REQUIRES_RESTART) != 0;
        ++m_revision;
    }
    return true;
}

void ModRegistry::ApplyStoredModEnabledStates() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& mod : m_mods) if (CanDisableMod(mod.mod_id)) ids.push_back(mod.mod_id);
    }
    auto& config = HostConfigStore::Instance();
    for (const auto& id : ids) ApplyModEnabled(id, config.IsModEnabled(id), false);
}
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_IsModEnabled(const char* mod_id) {
    if (!mod_id || !cmm::SafeModId(mod_id)) return -1;
    try { return cmm::ModRegistry::Instance().IsModEnabled(mod_id) ? 1 : 0; } catch (...) { return -1; }
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetEnabledListener(const char* mod_id, CrimsonModEnabledChangedFn on_changed,
                                                                  void* user_data, uint32_t flags) {
    if (!mod_id) return 0;
    try { return cmm::ModRegistry::Instance().SetModEnabledListener(mod_id, on_changed, user_data, flags) ? 1 : 0; } catch (...) { return 0; }
}
