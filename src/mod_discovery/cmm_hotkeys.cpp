#include "cmm_registry.h"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_callback_watchdog.h"
#include "../overlay/cmm_overlay.h"
#include <algorithm>
#include <cstring>
#include <utility>

namespace cmm {
namespace {
bool ValidId(const std::string& id) {
    return !id.empty() && id.size() <= 256 && id.find_first_of("\r\n") == id.npos;
}

bool ParseHotkey(std::string_view text, HotkeyBindingState& result) {
    using namespace crimson::binding_detail;
    text = Trim(text);
    if (text.empty() || text.size() > 256) return false;
    bool pad = false, explicitDevice = false;
    if (NameEquals(text.substr(0, 9), "Keyboard:")) {
        text.remove_prefix(9); explicitDevice = true;
    } else if (NameEquals(text.substr(0, 8), "Gamepad:")) {
        text.remove_prefix(8); explicitDevice = true; pad = true;
    }
    if (!crimson::ParseBinding(text, result.binding, pad)) {
        if (explicitDevice || !crimson::ParseBinding(text, result.binding, true)) return false;
    }
    result.text = std::string(result.binding.gamepad ? "Gamepad:" : "Keyboard:") + crimson::SerializeBinding(result.binding);
    return true;
}

bool KeyDown(const HotkeyInputSnapshot& input, unsigned key) {
    if (key == VK_CONTROL) return input.keys[key] || input.keys[VK_LCONTROL] || input.keys[VK_RCONTROL];
    if (key == VK_MENU) return input.keys[key] || input.keys[VK_LMENU] || input.keys[VK_RMENU];
    if (key == VK_SHIFT) return input.keys[key] || input.keys[VK_LSHIFT] || input.keys[VK_RSHIFT];
    return key < input.keys.size() && input.keys[key];
}

bool MatchesKeyboard(const crimson::Binding& binding, const HotkeyInputSnapshot& input) {
    const auto key = binding.code;
    unsigned modifiers = 0;
    if (key != VK_CONTROL && key != VK_LCONTROL && key != VK_RCONTROL && KeyDown(input, VK_CONTROL)) modifiers |= 1;
    if (key != VK_MENU && key != VK_LMENU && key != VK_RMENU && KeyDown(input, VK_MENU)) modifiers |= 2;
    if (key != VK_SHIFT && key != VK_LSHIFT && key != VK_RSHIFT && KeyDown(input, VK_SHIFT)) modifiers |= 4;
    return KeyDown(input, key) && binding.modifiers == modifiers;
}

// SEH 在叶函数中隔离；外层看门狗负责耗时观测。
// Isolate SEH in a leaf function; the outer watchdog observes callback duration.
void SafeHotkeyCallback(CrimsonHotkeyCallbackFn fn, const CrimsonHotkeyEvent* event, void* data) noexcept {
    __try { fn(event, data); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
}

bool ModRegistry::SetHotkeyListener(const std::string& mod_id, const std::string& id, const CrimsonHotkeyListener* config) {
    if (!ValidId(mod_id) || !ValidId(id)) return false;
    std::shared_ptr<HotkeyListenerState> next;
    if (config) {
        if (config->struct_size != sizeof(*config) || !config->on_triggered ||
            config->flags != 0 || config->enabled > 1 ||
            config->binding_count > 32 || (config->binding_count && !config->bindings)) return false;
        next = std::make_shared<HotkeyListenerState>();
        next->mod_id = mod_id; next->listener_id = id;
        next->tab_key = config->tab_key ? config->tab_key : "";
        next->item_key = config->item_key ? config->item_key : "";
        if (!next->tab_key.empty() || !next->item_key.empty()) {
            if (!ValidId(next->tab_key) || !ValidId(next->item_key) || config->binding_count) return false;
        }
        next->callback = config->on_triggered; next->user_data = config->user_data;
        next->enabled = config->enabled != 0;
        for (unsigned i = 0; i < config->binding_count; ++i) {
            HotkeyBindingState binding;
            if (!config->bindings[i] || !ParseHotkey(config->bindings[i], binding)) return false;
            if (std::none_of(next->bindings.begin(), next->bindings.end(), [&](const auto& b) { return b.text == binding.text; }))
                next->bindings.push_back(std::move(binding));
        }
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(next->callback), &module)) return false;
        next->callback_module = {module, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); }};
    }
    // 被替换的监听在解锁后释放，避免在宿主锁内 FreeLibrary。
    // Replaced listeners are released after unlocking so FreeLibrary never runs under host locks.
    std::shared_ptr<HotkeyListenerState> previous;
    std::lock_guard serial(m_hotkey_mutex);
    std::lock_guard lock(m_mutex);
    if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& mod) { return mod.mod_id == mod_id; })) return false;
    const auto key = mod_id + "\n" + id;
    const auto found = m_hotkeys.find(key);
    if (!next) {
        if (found != m_hotkeys.end()) { found->second->active = false; previous = std::move(found->second); m_hotkeys.erase(found); }
        return true;
    }
    if (found != m_hotkeys.end()) {
        found->second->active = false;
        previous = std::exchange(found->second, std::move(next));
    } else {
        m_hotkeys.emplace(key, std::move(next));
    }
    return true;
}

bool ModRegistry::SetHotkeyEnabled(const std::string& mod_id, const std::string& id, bool enabled) {
    if (!ValidId(mod_id) || !ValidId(id)) return false;
    std::lock_guard serial(m_hotkey_mutex);
    std::lock_guard lock(m_mutex);
    const auto found = m_hotkeys.find(mod_id + "\n" + id);
    if (found == m_hotkeys.end()) return false;
    auto& listener = *found->second;
    if (listener.enabled != enabled) {
        listener.enabled = enabled;
        for (auto& binding : listener.bindings) binding.armed.fill(false);
    }
    return true;
}

bool ModRegistry::HasHotkeyListeners() const {
    std::lock_guard lock(m_mutex);
    return !m_hotkeys.empty();
}

void ModRegistry::RemoveHotkeysLocked(const std::string* mod_id, std::vector<std::shared_ptr<void>>& released) {
    std::erase_if(m_hotkeys, [&](const auto& entry) {
        if (mod_id && entry.second->mod_id != *mod_id) return false;
        entry.second->active = false;
        released.push_back(entry.second);
        return true;
    });
}

void ModRegistry::ResolveHotkeyItem(HotkeyListenerState& listener, std::unique_lock<std::recursive_mutex>& serial) {
    if (listener.item_key.empty()) return;
    std::size_t modIndex = SIZE_MAX, tabIndex = SIZE_MAX;
    {
        std::lock_guard lock(m_mutex);
        if (listener.resolved_revision == m_revision) return;
        for (std::size_t i = 0; i < m_mods.size(); ++i) if (m_mods[i].mod_id == listener.mod_id) { modIndex = i; break; }
    }
    if (modIndex == SIZE_MAX) return;
    const auto language = I18nManager::Instance().GetActiveLanguage();
    // get_tabs/get_homepage/get_tab_content 不属于热键回调契约，调用期间释放串行锁，
    // 让它们可以等待正在注册或注销的工作线程；只有本线程分发，重新加锁后再检查监听状态。
    // get_tabs/get_homepage/get_tab_content are not covered by the hotkey callback contract; release the serialization lock
    // while they run so they may wait for a worker that registers or unregisters, then re-check the listener after relocking.
    serial.unlock();
    // 首次采样主动加载设置，不要求玩家先打开对应页签；失败仅在修订变化后重试。
    // Load settings on first sampling without requiring the player to open the tab; failures retry only after a revision change.
    EnsureModTabsLoaded(modIndex, language);
    {
        std::lock_guard lock(m_mutex);
        if (modIndex < m_mods.size() && m_mods[modIndex].mod_id == listener.mod_id) {
            const auto& tabs = m_mods[modIndex].tabs;
            for (std::size_t i = 0; i < tabs.size(); ++i) if (tabs[i].key == listener.tab_key) { tabIndex = i; break; }
        }
    }
    if (tabIndex != SIZE_MAX) EnsureTabContentLoaded(modIndex, tabIndex, language);
    serial.lock();
    if (!listener.active) return;
    std::string text;
    {
        std::lock_guard lock(m_mutex);
        for (const auto& mod : m_mods) if (mod.mod_id == listener.mod_id)
            for (const auto& tab : mod.tabs) if (tab.key == listener.tab_key && tab.content_loaded)
                for (const auto& section : tab.sections) for (const auto& item : section.items)
                    if (item.key == listener.item_key && item.current_value.type == CRIMSON_VALUE_STRING && !item.current_value.str_val.empty()) {
                        if (item.control_type == CRIMSON_CONTROL_KEYBIND) text = "Keyboard:" + item.current_value.str_val;
                        if (item.control_type == CRIMSON_CONTROL_GAMEPAD_BIND) text = "Gamepad:" + item.current_value.str_val;
                    }
        listener.resolved_revision = m_revision;
    }
    if (text == listener.item_binding) return;
    std::vector<HotkeyBindingState> bindings;
    HotkeyBindingState binding;
    if (!text.empty() && ParseHotkey(text, binding)) bindings.push_back(std::move(binding));
    listener.item_binding = std::move(text);
    listener.bindings = std::move(bindings);
}

void ModRegistry::DispatchHotkeys(const HotkeyInputSnapshot& input) {
    // 快照先于锁声明，最后一个引用在解锁后释放。
    // The snapshot is declared before the lock so its last references drop after unlocking.
    std::vector<std::shared_ptr<HotkeyListenerState>> listeners;
    std::unique_lock serial(m_hotkey_mutex);
    if (m_dispatching_hotkeys) return;
    m_dispatching_hotkeys = true;
    struct Reset { bool& flag; ~Reset() { flag = false; } } reset{m_dispatching_hotkeys};
    {
        std::lock_guard lock(m_mutex);
        for (const auto& entry : m_hotkeys) listeners.push_back(entry.second);
    }
    const auto blocked = [&] {
        return !input.foreground || input.menu_open || input.editing || input.capturing || input.dialog ||
            Overlay::Instance().BlocksModHotkeys();
    };
    const auto disarm = [&] {
        for (const auto& listener : listeners)
            for (auto& binding : listener->bindings) binding.armed.fill(false);
    };
    if (blocked()) { disarm(); return; }
    for (const auto& listener : listeners) {
        if (!listener->active || !listener->enabled) continue;
        ResolveHotkeyItem(*listener, serial);
        if (!listener->active || !listener->enabled) continue;
        for (auto& binding : listener->bindings) {
            for (unsigned device = 0; device < (binding.binding.gamepad ? 4u : 1u); ++device) {
                // 回调可能立即打开弹窗或请求菜单，必须停止本帧剩余监听并要求关闭后重新按下。
                // A callback can open a dialog or request the menu; stop remaining listeners this frame and require a fresh press after closing.
                if (blocked()) { disarm(); return; }
                if (!listener->active || !listener->enabled) break;
                const bool connected = !binding.binding.gamepad || input.connected[device];
                const bool down = binding.binding.gamepad ?
                    (input.pads[device] & binding.binding.code) == binding.binding.code : MatchesKeyboard(binding.binding, input);
                if (!connected) { binding.armed[device] = false; continue; }
                if (!down) { binding.armed[device] = true; continue; }
                if (!binding.armed[device]) continue;
                binding.armed[device] = false;
                CrimsonHotkeyEvent event{sizeof(event), listener->mod_id.c_str(), listener->listener_id.c_str(),
                    binding.text.c_str(), listener->tab_key.c_str(), listener->item_key.c_str(),
                    binding.binding.gamepad ? device : CRIMSON_HOTKEY_KEYBOARD_INDEX};
                InvokeModCallback(listener->mod_id, "on_hotkey_triggered", SafeHotkeyCallback, listener->callback, &event, listener->user_data);
            }
        }
    }
    if (blocked()) disarm();
}
}

namespace {
int SetListener(const char* mod, const char* id, const CrimsonHotkeyListener* listener) {
    if (!mod || !id) return 0;
    try { return cmm::ModRegistry::Instance().SetHotkeyListener(mod, id, listener); } catch (...) { return 0; }
}
int SetEnabled(const char* mod, const char* id, int enabled) {
    if (!mod || !id || (enabled != 0 && enabled != 1)) return 0;
    try { return cmm::ModRegistry::Instance().SetHotkeyEnabled(mod, id, enabled != 0); } catch (...) { return 0; }
}
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_GetHotkeyApi(uint32_t version, void* output, uint32_t size) {
    if (version != CRIMSON_HOTKEY_API_VERSION_1 || !output || size < sizeof(CrimsonHotkeyApiV1)) return 0;
    const CrimsonHotkeyApiV1 api{CRIMSON_HOTKEY_API_VERSION_1, sizeof(api), &SetListener, &SetEnabled};
    std::memcpy(output, &api, sizeof(api));
    return 1;
}
