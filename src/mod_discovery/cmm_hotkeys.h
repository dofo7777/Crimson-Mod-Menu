// 物理输入快照与监听状态；仅热键串行锁保护状态，不把模组回调放进注册表锁。
// Physical input snapshots and listener state; the hotkey serialization lock guards state without invoking mods under the registry lock.
#pragma once
#include "crimson_mod_menu_hotkey_api.h"
#include "crimson_mod_menu_helpers.hpp"
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace cmm {
struct HotkeyInputSnapshot {
    std::array<bool, 256> keys{};
    std::array<unsigned, 4> pads{};
    std::array<bool, 4> connected{};
    bool foreground = false;
    bool menu_open = false;
    bool editing = false;
    bool capturing = false;
    bool dialog = false;
};

struct HotkeyBindingState {
    crimson::Binding binding;
    std::string text;
    std::array<bool, 4> armed{};
};

struct HotkeyListenerState {
    std::string mod_id, listener_id, tab_key, item_key;
    std::vector<HotkeyBindingState> bindings;
    std::shared_ptr<void> callback_module;
    CrimsonHotkeyCallbackFn callback = nullptr;
    void* user_data = nullptr;
    bool enabled = false;
    bool active = true;
    std::uint64_t resolved_revision = 0;
    std::string item_binding;
};
}
