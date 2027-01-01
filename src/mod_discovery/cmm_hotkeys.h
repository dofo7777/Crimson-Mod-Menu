// 物理输入快照与监听状态；仅热键串行锁保护状态，不把模组回调放进注册表锁。
// Physical input snapshots and listener state; the hotkey serialization lock guards state without invoking mods under the registry lock.
#pragma once
#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu.hpp"
#include <array>
#include <bitset>
#include <memory>
#include <string>
#include <vector>

namespace cmm {
struct HotkeyInputSnapshot {
    std::array<bool, 256> keys{};
    std::array<unsigned, 4> pads{};
    std::array<bool, 4> connected{};
    // 映射设备共存时，附加输入源仅处理映射接口无法表达的绑定。
    // Auxiliary sources handle only bindings unavailable through a concurrent mapped controller.
    std::array<unsigned, 4> requiredButtons{};
    bool foreground = false;
    bool menu_open = false;
    bool editing = false;
    bool capturing = false;
    bool dialog = false;

    // 只采样已启用绑定需要的键，单次分发中每个键最多读一次。
    // Sample only keys needed by enabled bindings and read each at most once per dispatch.
    bool (*read_key)(unsigned) = nullptr;
    std::bitset<256> sampled{};
    bool Down(unsigned key) {
        if (!key || key >= keys.size()) return false;
        if (read_key && !sampled[key]) {
            keys[key] = read_key(key);
            sampled.set(key);
        }
        return keys[key];
    }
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
    std::uint32_t flags = 0;
    bool enabled = false;
    bool active = true;
    std::uint64_t resolved_revision = 0;
    std::string item_binding;
};
}
