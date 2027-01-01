#include "api/cmm_draw_scope.h"
// Crimson Mod Menu 模组注册中心实现：Mod 注册/注销、页签与设置项的按需懒加载、设置变更分发、自定义页面/自绘行/叠加层生命周期
// Crimson Mod Menu mod-registry implementation: mod registration, lazy loading of tabs/items, setting-change dispatch, custom page/row/overlay lifecycles
#include "cmm_control_values.h"
#include "cmm_charts.h"
#include "cmm_numeric_step.h"
#include "cmm_registry.h"
#include "cmm_mod_persistence.h"
#include "../core/cmm_mod_log.h"
#include "../overlay/hook/cmm_managed_hooks.h"
#include "../overlay/hook/cmm_frame_capture.h"
#include "crimson_mod_menu.hpp"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"
#include "../core/cmm_diagnostics.h"
#include "../core/cmm_callback_watchdog.h"
#include "../core/cmm_config.h"
#include "../overlay/cmm_overlay.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>
#include <string_view>
#include <thread>

namespace cmm {
// 回调离开注册表锁后仍持有代码所在模块；不等待渲染线程，也不永久固定模块。
// Retain callback code beyond the registry lock without waiting on rendering or permanently pinning modules.
template<class Function>
std::shared_ptr<void> RetainCallbackModule(Function callback) {
    HMODULE module = nullptr;
    if (!callback || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(callback), &module)) return {};
    return {module, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); }};
}

namespace {
// 匿名命名空间：仅本翻译单元可见的内部辅助函数
// Anonymous namespace: internal helpers local to this translation unit

// 安全地把 C 字符串转成 std::string，空指针返回空串
// Safely convert a C string to std::string; nullptr yields an empty string
std::string SafeStr(const char* s) {
    return s ? std::string(s) : std::string();
}

// 按 ASCII 大小写不敏感比较模组 ID，避免同一文件系统上出现指向同一文件的重复 ID。
// Compare mod IDs case-insensitively in ASCII so one file system cannot hold two IDs pointing at the same file.
bool IdEqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

// 只比较活动值字段，忽略联合体转换留下的无关数据。
// Compare only active value fields, ignoring unrelated data left by value conversions.
bool SameSettingValue(const OwnedSettingValue& a, const OwnedSettingValue& b) {
    if (a.type != b.type) return false;
    switch (a.type) {
        case CRIMSON_VALUE_NONE: return true;
        case CRIMSON_VALUE_BOOL: return a.bool_val == b.bool_val;
        case CRIMSON_VALUE_INT: return a.int_val == b.int_val;
        case CRIMSON_VALUE_FLOAT: return a.float_val == b.float_val;
        case CRIMSON_VALUE_STRING: return a.str_val == b.str_val;
        case CRIMSON_VALUE_COLOR: return a.color_val.r == b.color_val.r && a.color_val.g == b.color_val.g &&
            a.color_val.b == b.color_val.b && a.color_val.a == b.color_val.a;
        default: return false;
    }
}

// 在首次编辑前复制基线，使改回原值、内容刷新和字符串生命周期均得到正确处理。
// Copy the baseline before the first edit to handle reverted values, content refreshes and string lifetimes.
void RememberRestartBaseline(RegisteredMod& mod, const std::string& tab, const RegisteredItem& item) {
    if (item.requires_restart && !item.read_only && item.current_value.type != CRIMSON_VALUE_NONE &&
        !mod.managed_tabs.contains(tab)) {
        auto [change, inserted] = mod.restart_baselines.try_emplace(tab + "\n" + item.key,
            RestartSettingChange{item.current_value});
        change->second.revision = ++mod.restart_revision;
    }
}

// 样式按模组、页签和条目保存；加载或替换内容时映射到当前表格的数据单元格。
// Store styles by mod, tab and item, mapping them to current data cells when loading or replacing content.
void ApplyTableCellStyles(const RegisteredMod& mod, const std::string& tab, RegisteredItem& item) {
    const auto presentation = mod.item_presentations.find(tab + "\n" + item.key);
    item.presentation = presentation == mod.item_presentations.end() ? 0u : presentation->second;
    const auto radial = mod.item_radial_flags.find(tab + "\n" + item.key);
    item.radial_flags = radial == mod.item_radial_flags.end() ? 0u : radial->second;
    const auto radial_cfg = mod.item_radial_configs.find(tab + "\n" + item.key);
    item.radial_config = radial_cfg == mod.item_radial_configs.end() ? RadialItemConfig{} : radial_cfg->second;
    const auto icon = mod.item_icons.find(tab + "\n" + item.key);
    item.icon = icon == mod.item_icons.end() ? nullptr : icon->second;
    const auto tooltip = mod.item_tooltips.find(tab + "\n" + item.key);
    item.tooltip = tooltip == mod.item_tooltips.end() ? std::string() : tooltip->second;
    item.table_text_colors.clear();
    if (item.control_type != CRIMSON_CONTROL_TABLE) return;
    const auto found = mod.table_cell_styles.find(tab + "\n" + item.key);
    if (found == mod.table_cell_styles.end()) return;
    item.table_text_colors.resize(static_cast<std::size_t>(item.table_row_count) * item.table_column_count);
    for (const auto& style : found->second) {
        if (style.row < item.table_row_count && style.column < item.table_column_count)
            item.table_text_colors[static_cast<std::size_t>(style.row) * item.table_column_count + style.column] = style.text_color;
    }
}

// 浏览器入口只接受有主机名的网页地址，不把文件路径或自定义协议交给系统执行。
// The browser action accepts web addresses with a host, keeping file paths and custom protocols out of shell dispatch.
std::string NormalizeHomepageUrl(const char* value) {
    auto url = SafeStr(value);
    const auto first = url.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    url = url.substr(first, url.find_last_not_of(" \t\r\n") - first + 1);
    const std::size_t hostStart = _strnicmp(url.c_str(), "https://", 8) == 0 ? 8 :
        _strnicmp(url.c_str(), "http://", 7) == 0 ? 7 : 0;
    if (!hostStart || hostStart == url.size()) return {};
    if (url.find_first_of("/?#", hostStart) == hostStart) return {};
    for (const unsigned char ch : url) {
        if (ch <= 0x20 || ch == 0x7f || ch == '\\') return {};
    }
    return url;
}

// 校验控件类型是否落在合法枚举区间 [TOGGLE, FILE_PATH]
// Check the control type is within the valid enum range [TOGGLE, FILE_PATH]
bool ValidControlType(CrimsonControlType t) noexcept {
    return t >= CRIMSON_CONTROL_TOGGLE && t <= CRIMSON_CONTROL_COLOR_RGB;
}

// 校验绑定字符串与控件类型是否匹配（键盘绑定不能含手柄键，手柄绑定反之）
// Validate a binding string against the control type (keyboard binds must not contain gamepad keys, gamepad binds the opposite)
bool IsCompatibleBindingValue(CrimsonControlType type, const std::string& val) {
    // 非绑定类控件直接放行
    // Non-binding controls always pass
    if (type != CRIMSON_CONTROL_KEYBIND && type != CRIMSON_CONTROL_GAMEPAD_BIND) return true;
    // 空绑定值视为兼容
    // An empty binding counts as compatible
    if (val.empty()) return true;
    crimson::Binding b{};
    // 绑定串解析失败视为不兼容
    // An unparseable binding string counts as incompatible
    return crimson::ParseBinding(val, b, type == CRIMSON_CONTROL_GAMEPAD_BIND);
}

BindingFilter FindBindingFilter(const RegisteredMod& mod,const std::string& tab,const std::string& item) {
    auto found=mod.binding_filters.find(tab+"\n"+item);
    if (found==mod.binding_filters.end()) found=mod.binding_filters.find("\n"+item);
    return found==mod.binding_filters.end() ? BindingFilter{} : found->second;
}

bool AllowedBinding(const RegisteredMod& mod,const std::string& tab,const RegisteredItem& item,const std::string& text) {
    if (item.control_type!=CRIMSON_CONTROL_KEYBIND && item.control_type!=CRIMSON_CONTROL_GAMEPAD_BIND) return true;
    if (text.empty()) return true;
    crimson::Binding binding{};
    return crimson::ParseBinding(text,binding,item.control_type==CRIMSON_CONTROL_GAMEPAD_BIND) &&
        FindBindingFilter(mod,tab,item.key).Allows(binding.gamepad,binding.code);
}

// 以下叶函数隔离回调边界内的 SEH；外层监视耗时，无法修复内存损坏或中断死循环。
// These leaf functions contain SEH at the callback boundary; outer timing cannot repair memory corruption or interrupt infinite loops.
// 这些 SEH 隔离函数不得标注 noexcept，否则 MSVC x64 会选用在部分 Wine 运行时中为桩实现的 __C_specific_handler_noexcept。
// Keep these SEH guards free of noexcept, as MSVC x64 would otherwise select __C_specific_handler_noexcept which is a stub in some Wine runtimes.
// 安全调用 Mod 的 get_mod_info 回调
// Safely invoke the mod's get_mod_info callback
int SafeInvokeGetInfo(CrimsonModGetInfoFn fn, const char* lang, CrimsonModInfo* out, void* ud) {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_homepage 回调
// Safely invoke the mod's get_homepage callback
int SafeInvokeGetHomepage(CrimsonModGetHomepageFn fn, const char* lang, CrimsonModHomepage* out, void* ud) {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_tabs 回调
// Safely invoke the mod's get_tabs callback
int SafeInvokeGetTabs(CrimsonModGetTabsFn fn, const char* lang, CrimsonModTabList* out, void* ud) {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_tab_content 回调
// Safely invoke the mod's get_tab_content callback
int SafeInvokeGetTabContent(CrimsonModGetTabContentFn fn, const char* tab, const char* lang, CrimsonModTabContent* out, void* ud) {
    if (!fn) return 0;
    __try { return fn(tab, lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// 安全分发 on_setting_changed 回调（tab_key 缺省时传空串）
// Safely dispatch on_setting_changed (tab_key falls back to an empty string)
void SafeInvokeChanged(CrimsonModOnSettingChangedFn fn,
                       const char* tab_key,
                       const char* item_key,
                       const CrimsonSettingValue* val,
                       void* user_data) {
    if (!fn || !item_key || !val) return;
    __try {
        fn(tab_key ? tab_key : "", item_key, val, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_setting_changed raised an exception for key=%s", item_key);
    }
}

// 安全分发 on_item_activated 回调
// Safely dispatch on_item_activated
void SafeInvokeItemActivated(CrimsonModOnItemActivatedFn fn,
                             const char* tab_key,
                             const char* item_key,
                             void* user_data) {
    if (!fn || !item_key) return;
    __try {
        fn(tab_key ? tab_key : "", item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_item_activated raised an exception for key=%s", item_key);
    }
}

// 安全分发 on_button_clicked 回调
// Safely dispatch on_button_clicked
void SafeInvokeButtonClicked(CrimsonModOnButtonClickedFn fn,
                             const char* tab_key,
                             const char* item_key,
                             void* user_data) {
    if (!fn || !item_key) return;
    __try {
        fn(tab_key ? tab_key : "", item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_button_clicked raised an exception for key=%s", item_key);
    }
}

// 安全调用 reset_defaults 回调（tab_key 可为 nullptr 表示全部页签）
// Safely invoke reset_defaults (tab_key may be nullptr for all tabs)
void SafeInvokeResetDefaults(CrimsonModResetDefaultsFn fn, const char* tab_key, void* user_data) {
    if (!fn) return;
    __try {
        fn(tab_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod reset_defaults raised an exception");
    }
}

// 保存回调返回 void，失败标记仅作用于当前调用，嵌套保存各自维护状态。
// The save callback returns void. Scope failure reports to the current invocation, including nested saves.
struct SaveInvocation {
    void* user_data;
    bool failed;
};
thread_local SaveInvocation* active_save = nullptr;

bool SafeInvokeSaveConfig(CrimsonModSaveConfigFn fn, const CrimsonModConfigEntry* entries, std::uint32_t count, void* user_data) {
    if (!fn) return false;
    SaveInvocation current{user_data, false};
    auto* previous = active_save;
    active_save = &current;
    __try {
        fn(entries, count, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        current.failed = true;
        LogError("Mod on_save_config raised an exception");
    }
    active_save = previous;
    return !current.failed;
}

// 安全调用自绘行 on_custom_row_enter
// Safely invoke custom-row on_custom_row_enter
void SafeInvokeCustomRowEnter(CrimsonModCustomRowEnterFn fn, const char* tab_key, const char* item_key, void* user_data) {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_enter raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_exit
// Safely invoke custom-row on_custom_row_exit
void SafeInvokeCustomRowExit(CrimsonModCustomRowExitFn fn, const char* tab_key, const char* item_key, void* user_data) {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_exit raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_render
// Safely invoke custom-row on_custom_row_render
void SafeInvokeCustomRowRender(CrimsonModCustomRowRenderFn fn, const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void* user_data) {
    if (!fn) return;
    __try { fn(tab_key, item_key, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_render raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_input，返回事件是否被消费
// Safely invoke custom-row on_custom_row_input; returns whether the event was consumed
int SafeInvokeCustomRowInput(CrimsonModCustomRowInputFn fn, const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* ev, void* user_data) {
    if (!fn) return 0;
    __try { return fn(tab_key, item_key, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_input raised an exception for %s/%s", tab_key, item_key);
        return 0;
    }
}

// 安全调用自定义页面 on_enter
// Safely invoke custom-page on_enter
void SafeInvokeCustomPageEnter(void (*fn)(const char*, void*), const char* page_id, void* user_data) {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_enter raised an exception for %s", page_id);
    }
}

// 安全调用自定义页面 on_render
// Safely invoke custom-page on_render
void SafeInvokeCustomPageRender(void (*fn)(const char*, const CrimsonCustomRenderContext*, void*), const char* page_id, const CrimsonCustomRenderContext* ctx, void* user_data) {
    if (!fn) return;
    __try { fn(page_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_render raised an exception for %s", page_id);
    }
}

// 安全调用自定义页面 on_input，返回事件是否被消费
// Safely invoke custom-page on_input; returns whether the event was consumed
int SafeInvokeCustomPageInput(int (*fn)(const char*, const CrimsonCustomInputEvent*, void*), const char* page_id, const CrimsonCustomInputEvent* ev, void* user_data) {
    if (!fn) return 0;
    __try { return fn(page_id, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_input raised an exception for %s", page_id);
        return 0;
    }
}

// 安全调用自定义页面 on_exit
// Safely invoke custom-page on_exit
void SafeInvokeCustomPageExit(void (*fn)(const char*, void*), const char* page_id, void* user_data) {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_exit raised an exception for %s", page_id);
    }
}

// 安全调用叠加层 render_fn
// Safely invoke an overlay layer's render_fn
void SafeInvokePresent(CrimsonPresentFn fn, const char* id, const CrimsonPresentFrame* frame, void* user) {
    __try { fn(id, frame, user); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Present layer failed for %s", id);
    }
}

void SafeInvokeOverlayRender(CrimsonModOverlayRenderFn fn, const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data) {
    if (!fn) return;
    __try { fn(layer_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod overlay render_fn raised an exception for %s", layer_id);
    }
}

void CloseAdmission(const std::shared_ptr<CallbackGate>& gate) {
    if (!gate) return;
    std::lock_guard lock(gate->mutex);
    gate->accepting = false;
}

// 禁止新进入回调并等待活动计数归零；返回后其他线程的旧回调绝不会再执行或仍在执行。
// Block new callback entries and wait for the active count to drain; after this returns no old callback on other threads runs or is still running.
void RetireCallback(const std::shared_ptr<CallbackGate>& gate) {
    if (!gate) return;
    std::unique_lock lock(gate->mutex);
    gate->accepting = false;
    // 只等待其他线程的回调：回调内注销自身图层不能等自己，否则自死锁。
    // Wait only for other threads' callbacks: a callback unregistering its own layer must not wait for itself, or it self-deadlocks.
    const auto self = std::this_thread::get_id();
    gate->cv.wait(lock, [&] {
        return std::none_of(gate->activeThreads.begin(), gate->activeThreads.end(),
            [&](const std::thread::id& id) { return id != self; });
    });
}

// 渲染线程进入回调时登记活动计数与所在线程，离开时注销并唤醒等待拆除的线程；门控已关闭时进入失败。
// The render thread registers the active count and its thread id on callback entry and removes them on exit, waking threads waiting to tear down; entry fails once the gate is closed.
struct CallbackScope {
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;
    std::shared_ptr<CallbackGate> gate;
    bool entered = false;
    explicit CallbackScope(const std::shared_ptr<CallbackGate>& value) : gate(value) {
        if (!gate) { entered = true; return; }
        std::lock_guard lock(gate->mutex);
        if (!gate->accepting) return;
        gate->activeThreads.push_back(std::this_thread::get_id());
        ++gate->active;
        entered = true;
    }
    ~CallbackScope() {
        if (!gate || !entered) return;
        std::lock_guard lock(gate->mutex);
        const auto it = std::find(gate->activeThreads.begin(), gate->activeThreads.end(), std::this_thread::get_id());
        if (it != gate->activeThreads.end()) gate->activeThreads.erase(it);
        --gate->active;
        gate->cv.notify_all();
    }
};

template<class... Args>
auto InvokeRegistered(const std::shared_ptr<CallbackGate>& gate, Args&&... args) {
    CallbackScope scope(gate);
    using Result = decltype(InvokeModCallback(std::forward<Args>(args)...));
    if (!scope.entered) return Result{};
    return InvokeModCallback(std::forward<Args>(args)...);
}

// 安全调用注册中心登记的按钮回调
// Safely invoke a registry-registered button handler
void SafeInvokeButtonHandler(CrimsonModButtonCallbackFn fn, const char* mod_id, const char* item_key, void* user_data) {
    if (!fn) return;
    __try {
        fn(mod_id, item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Registered button handler raised an exception for %s/%s", mod_id, item_key);
    }
}

// 安全调用注册中心登记的条目激活回调
// Safely invoke a registry-registered item-activated handler
void SafeInvokeActivatedHandler(CrimsonModItemActivatedFn fn, const char* mod_id, const char* tab_key, const char* item_key, void* user_data) {
    if (!fn) return;
    __try {
        fn(mod_id, tab_key ? tab_key : "", item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Registered item activated handler raised an exception for %s/%s", mod_id, item_key);
    }
}

// 将单个 C 风格设置项描述解析为内部 RegisteredItem
// Parse a single C-style setting item descriptor into an internal RegisteredItem
// 与保存快照相同的资格：可写且带持久值的设置项。
// Same eligibility as the save snapshot: writable items carrying a persistent value.
bool PersistentItem(const RegisteredItem& item) {
    return !item.read_only && item.control_type != CRIMSON_CONTROL_BUTTON &&
        item.control_type != CRIMSON_CONTROL_EMPTY_ROW && item.control_type != CRIMSON_CONTROL_LONG_TEXT &&
        item.control_type != CRIMSON_CONTROL_CUSTOM_ROW;
}

using StoredTab = std::unordered_map<std::string, OwnedSettingValue>;
struct StoredChange {
    std::string tab_key, item_key;
    OwnedSettingValue value;
};

// 仅对启用宿主托管保存的模组读取；返回空指针表示未启用。
// Read only for mods with host-managed saving; a null pointer means it is disabled.
std::unique_ptr<StoredTab> ReadStoredTab(const std::string& mod_id, const std::string& tab_key) {
    auto& store = ModPersistenceStore::Instance();
    if (!store.IsEnabled(mod_id)) return {};
    return std::make_unique<StoredTab>(store.GetTabValues(mod_id, tab_key));
}

// 每个页签每会话只套用一次，避免刷新或切换语言覆盖尚未保存的编辑；对该控件无效的存储值被忽略。
// Apply once per tab and session so refreshes or language changes never override unsaved edits; stored values invalid for the control are ignored.
void ApplyStoredValues(RegisteredMod& mod, const std::string& tab, std::vector<RegisteredSection>& sections,
                       const StoredTab* stored, std::vector<StoredChange>& changes) {
    if (!stored || mod.managed_tabs.contains(tab)) return;
    const bool first = mod.persist_applied_tabs.insert(tab).second;
    if (!first || mod.persist_reset_tabs.contains(tab)) return;
    for (auto& section : sections) {
        for (auto& item : section.items) {
            if (!PersistentItem(item)) continue;
            const auto found = stored->find(item.key);
            if (found == stored->end() || !ValidValue(item, found->second) ||
                !AllowedBinding(mod, tab, item, found->second.str_val)) continue;
            auto value = found->second;
            MakeRgbOpaque(item.control_type, value);
            if (SameSettingValue(item.current_value, value)) continue;
            item.current_value = value;
            changes.push_back({tab, item.key, std::move(value)});
        }
    }
}

// 存储值与模组提供的值不同时通知模组，使其运行时状态与菜单一致。
// Notify the mod when a stored value differs from the value it supplied, keeping its runtime state in line with the menu.
void NotifyStoredChanges(const std::shared_ptr<CallbackGate>& callbackGate, const std::string& mod_id, CrimsonModOnSettingChangedFn fn, void* user_data,
                         const std::vector<StoredChange>& changes) {
    if (!fn) return;
    for (const auto& change : changes) {
        CrimsonSettingValue c_val = change.value.ToC();
        InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, fn, change.tab_key.c_str(),
                          change.item_key.c_str(), &c_val, user_data);
    }
}

bool ParseSingleItem(const CrimsonModSettingItem& c_item, RegisteredItem& item) {
    if (!c_item.key || c_item.key[0] == '\0') return false;

    item.key = c_item.key;
    item.title = c_item.title ? SafeStr(c_item.title) : item.key;
    item.description = SafeStr(c_item.description);
    item.control_type = c_item.control_type;
    item.default_value = OwnedSettingValue::FromC(c_item.default_value);
    item.current_value = OwnedSettingValue::FromC(c_item.current_value);
    if (item.current_value.type == CRIMSON_VALUE_NONE) {
        item.current_value = item.default_value;
    }
    if (!IsCompatibleBindingValue(item.control_type, item.default_value.str_val)) {
        item.default_value.str_val.clear();
    }
    if (!IsCompatibleBindingValue(item.control_type, item.current_value.str_val)) {
        item.current_value.str_val.clear();
    }

    item.min_value = c_item.constraints.min_value;
    item.max_value = c_item.constraints.max_value;
    item.step = (std::isfinite(c_item.constraints.step) && c_item.constraints.step > 0.0f) ? c_item.constraints.step : 1.0f;
    item.is_integer = (c_item.constraints.is_integer != 0);
    if (item.control_type == CRIMSON_CONTROL_SLIDER || item.control_type == CRIMSON_CONTROL_NUMBER) {
        // 数值约束必须有限且有序；整数控件的范围不允许明显越出 int32（float 圆整到 2^31 的边界值除外，交互路径会二次钳制）。
        // Numeric constraints must be finite and ordered; integer ranges must not clearly exceed int32 (except the boundary float rounds to 2^31, which the interaction path clamps again).
        const double dmin = static_cast<double>(item.min_value), dmax = static_cast<double>(item.max_value);
        if (!std::isfinite(dmin) || !std::isfinite(dmax) || dmin > dmax) return false;
        if (item.is_integer && (dmin < -2147483648.0 || dmax > 2147483648.0)) return false;
    }
    item.value_format = SafeStr(c_item.constraints.value_format);
    item.options.clear();
    const auto count = c_item.constraints.option_count;
    const auto labels = c_item.constraints.options;
    const bool large = count > kInlineOptionLimit;
    if (large && (item.control_type != CRIMSON_CONTROL_DROPDOWN || !labels ||
                  count > CRIMSON_DROPDOWN_MAX_OPTIONS)) return false;
    if (labels && count) {
        OptionLabels::List owned;
        owned.reserve(count);
        std::size_t remaining = CRIMSON_DROPDOWN_MAX_LABEL_BYTES;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (large) {
                if (!labels[i]) return false;
                const auto bytes = strnlen(labels[i], remaining + 1);
                if (bytes > remaining) return false;
                remaining -= bytes;
                owned.emplace_back(labels[i], bytes);
            } else owned.push_back(SafeStr(labels[i]));
        }
        item.options = OptionLabels(std::move(owned));
        // 下拉框的初始下标在注册时校验（不仅大列表）：INT 类型的越界值直接拒绝；NONE 类型沿用既有宽容行为（其 int_val 恒为 0，交互路径会规范化）。
        // Dropdown initial indices are validated at registration (not only large lists): out-of-range INT values are rejected, while NONE-typed values keep the existing tolerant behavior (their int_val is always 0 and the interaction path normalizes it).
        const auto indexValid = [&](const OwnedSettingValue& v) {
            return v.type == CRIMSON_VALUE_NONE || ValidValue(item, v);
        };
        if ((item.control_type == CRIMSON_CONTROL_DROPDOWN || item.control_type == CRIMSON_CONTROL_ENUM_BUTTON) &&
            (!indexValid(item.default_value) || !indexValid(item.current_value))) return false;
    }
    // 文件路径不能套用普通文本的 64 字节上限，否则已确认的目标会被截断到另一条路径。
    // File paths must not inherit the 64-byte text default, which would truncate a confirmed destination into a different path.
    const std::uint32_t defMaxLen = item.control_type == CRIMSON_CONTROL_FILE_PATH ? 4094u :
                                  item.control_type == CRIMSON_CONTROL_FONT ? 255u :
                                  item.control_type == CRIMSON_CONTROL_MULTILINE_TEXT ? 1024u : 64u;
    item.max_length = c_item.constraints.max_length ? std::min(c_item.constraints.max_length, 4094u) : defMaxLen;
    item.placeholder = SafeStr(c_item.constraints.placeholder);
    item.button_text = SafeStr(c_item.constraints.button_text);
    item.custom_height = (c_item.constraints.custom_height > 0.0f)
                             ? std::clamp(c_item.constraints.custom_height, 24.0f, 600.0f)
                             : 64.0f;
    item.order_index = c_item.constraints.order_index;
    item.order_total = c_item.constraints.order_total;
    item.confirm_title = SafeStr(c_item.constraints.confirm_title);
    item.confirm_message = SafeStr(c_item.constraints.confirm_message);
    item.confirm_yes_text = SafeStr(c_item.constraints.confirm_yes_text);
    item.confirm_no_text = SafeStr(c_item.constraints.confirm_no_text);
    item.status_tone = c_item.constraints.status_tone;
    item.overlay_text = SafeStr(c_item.constraints.overlay_text);

    item.table_headers.clear();
    item.table_cells.clear();
    item.table_column_count = 0;
    item.table_row_count = 0;
    if (item.control_type == CRIMSON_CONTROL_TABLE) {
        if (c_item.constraints.table_column_count > CRIMSON_TABLE_MAX_COLUMNS ||
            c_item.constraints.table_row_count > CRIMSON_TABLE_MAX_ROWS) return false;
        item.table_column_count = c_item.constraints.table_column_count;
        item.table_row_count = c_item.constraints.table_row_count;
        if (item.table_row_count && (!item.table_column_count || !c_item.constraints.table_cells)) return false;
    }
    if (c_item.constraints.table_headers && item.table_column_count > 0) {
        item.table_headers.reserve(item.table_column_count);
        for (std::uint32_t c = 0; c < item.table_column_count; ++c) {
            item.table_headers.push_back(SafeStr(c_item.constraints.table_headers[c]));
        }
    }
    if (c_item.constraints.table_cells && item.table_column_count > 0 && item.table_row_count > 0) {
        const std::size_t totalCells = static_cast<std::size_t>(item.table_row_count) * item.table_column_count;
        item.table_cells.reserve(totalCells);
        for (std::size_t idx = 0; idx < totalCells; ++idx) {
            item.table_cells.push_back(SafeStr(c_item.constraints.table_cells[idx]));
        }
    }

    item.file_dialog_mode = c_item.constraints.file_dialog_mode;
    item.confirm_overwrite = (c_item.constraints.confirm_overwrite == 2u) ? 0u : 1u;
    item.file_filter = SafeStr(c_item.constraints.file_filter);
    item.initial_directory = SafeStr(c_item.constraints.initial_directory);
    item.read_only = (c_item.read_only != 0);
    item.hidden = (c_item.hidden != 0);
    item.requires_restart = (c_item.requires_restart != 0);

    if (!SafeIniName(item.key) || !ValidControlType(item.control_type)) return false;
    if (!SafeFormat(item.value_format, item.is_integer)) item.value_format.clear();
    // 数值项的初始值必须与 is_integer 一致，否则格式化与编辑校验会按错误类型处理。
    // Numeric items' initial values must match is_integer, or formatting and edit validation would use the wrong type.
    if (item.control_type == CRIMSON_CONTROL_SLIDER || item.control_type == CRIMSON_CONTROL_NUMBER) {
        CoerceNumericValue(item, item.default_value);
        CoerceNumericValue(item, item.current_value);
    } else if (item.control_type == CRIMSON_CONTROL_COLOR_RGB) {
        if (!ValidValue(item, item.default_value) || !ValidValue(item, item.current_value)) return false;
        MakeRgbOpaque(item.control_type, item.default_value);
        MakeRgbOpaque(item.control_type, item.current_value);
    }
    return true;
}

// 把 Mod 返回的 C 风格页签内容解析为内部 RegisteredSection 列表，并做安全上限校验
// Parse the mod's C-style tab content into internal RegisteredSection lists with safety caps
bool ParseSections(const CrimsonModTabContent& content, std::vector<RegisteredSection>& out_sections) {
    out_sections.clear();
    // 数量非零但指针为空属于非法数据，直接拒绝
    // A non-zero count with a null pointer is invalid data; reject it
    if (content.section_count > 0 && !content.sections) return false;
    // 设置项与表格数据行独立计数，超限拒绝，避免静默截断。
    // Count setting items separately from table data rows and reject excess instead of silently truncating.
    if (content.section_count > CRIMSON_TAB_MAX_ITEMS) return false;
    size_t rows = 0;
    std::set<std::string> keys;

    for (std::uint32_t s = 0; s < content.section_count; ++s) {
        const auto& c_sec = content.sections[s];
        RegisteredSection sec;
        // 分区缺 key 时按序号生成
        // Generate a section key from its index when missing
        sec.key = c_sec.key ? c_sec.key : std::format("sec_{}", s);
        sec.title = SafeStr(c_sec.title);
        sec.collapsible = (c_sec.collapsible != 0);
        sec.default_collapsed = sec.collapsible && (c_sec.default_collapsed != 0);

        // 同上：分区内 item 数量非零但指针为空则非法
        // Same as above: a non-zero item count with a null pointer is invalid
        if (c_sec.item_count > 0 && !c_sec.items) return false;
        if (c_sec.item_count > CRIMSON_TAB_MAX_ITEMS - rows) return false;
        for (std::uint32_t i = 0; i < c_sec.item_count; ++i) {
            const auto& c_item = c_sec.items[i];
            // 跳过没有 key 的条目
            // Skip entries without a key
            if (!c_item.key || c_item.key[0] == '\0') continue;

            RegisteredItem item;
            if (!ParseSingleItem(c_item, item)) {
                LogWarn("ParseSections item check failed for key '%s'", c_item.key);
                return false;
            }

            // 使用公开设置项上限，禁止重复键。
            // Enforce the public item limit and reject duplicate keys.
            const bool uniqueKey = keys.insert(item.key).second;
            if (++rows > CRIMSON_TAB_MAX_ITEMS || !uniqueKey) {
                LogWarn("ParseSections item check failed: rows=%zu unique=%d key='%s'",
                        rows, (int)uniqueKey, item.key.c_str());
                return false;
            }
            sec.items.push_back(std::move(item));
        }
        out_sections.push_back(std::move(sec));
    }
    return true;
}

// 生成本地化的“主页”页签标题（i18n 键 cmm_tab_home，缺省 "Home"）
// Produce the localized "Home" tab title (i18n key cmm_tab_home, default "Home")
std::string LocalizedHomepageTabTitle(const std::string& lang_code) {
    return I18nManager::Instance().GetTextForLanguage(lang_code, "cmm_tab_home", "Home");
}

// 匿名命名空间结束
// End of anonymous namespace
}

void ModRegistry::ReportSaveFailure(void* user_data) noexcept {
    if (active_save && active_save->user_data == user_data) active_save->failed = true;
}

// 把 C ABI 的 CrimsonSettingValue 深拷贝为持有 std::string 所有权的 OwnedSettingValue
// Deep-copy a C-ABI CrimsonSettingValue into an owning OwnedSettingValue that holds std::string storage
OwnedSettingValue OwnedSettingValue::FromC(const CrimsonSettingValue& v) {
    OwnedSettingValue out;
    out.type = v.type;
    switch (v.type) {
        case CRIMSON_VALUE_BOOL:   out.bool_val = (v.bool_val != 0); break;
        case CRIMSON_VALUE_INT:    out.int_val = v.int_val; break;
        case CRIMSON_VALUE_FLOAT:  out.float_val = v.float_val; break;
        case CRIMSON_VALUE_STRING: out.str_val = SafeStr(v.str_val); break;
        case CRIMSON_VALUE_COLOR:  out.color_val = v.color_val; break;
        default: break;
    }
    return out;
}

// 把内部持有值转换回 C ABI 结构（str_val 指向内部字符串，调用期间必须保持有效）
// Convert back to the C ABI struct (str_val points into the internal string; it must stay valid during the call)
CrimsonSettingValue OwnedSettingValue::ToC() const {
    CrimsonSettingValue out{};
    out.type = type;
    switch (type) {
        case CRIMSON_VALUE_BOOL:   out.bool_val = bool_val ? 1 : 0; break;
        case CRIMSON_VALUE_INT:    out.int_val = int_val; break;
        case CRIMSON_VALUE_FLOAT:  out.float_val = float_val; break;
        case CRIMSON_VALUE_STRING: out.str_val = str_val.c_str(); break;
        case CRIMSON_VALUE_COLOR:  out.color_val = color_val; break;
        default: break;
    }
    return out;
}

// Meyers 单例：线程安全的全局模组注册中心
// Meyers singleton: the thread-safe global mod registry
void RegisteredCustomPageBinding::Enter() const {
    InvokeRegistered(callbacksGate, modId, "custom_tab.on_enter", SafeInvokeCustomPageEnter,
        callbacks.on_enter, page_id.c_str(), user_data);
}

void RegisteredCustomPageBinding::Exit() const {
    InvokeRegistered(callbacksGate, modId, "custom_tab.on_exit", SafeInvokeCustomPageExit,
        callbacks.on_exit, page_id.c_str(), user_data);
}

void RegisteredCustomPageBinding::Input(const CrimsonCustomInputEvent& event) const {
    InvokeRegistered(callbacksGate, modId, "custom_tab.on_input", SafeInvokeCustomPageInput,
        callbacks.on_input, page_id.c_str(), &event, user_data);
}

void RegisteredCustomPageBinding::Render(const CrimsonCustomRenderContext& context) const {
    InvokeRegistered(callbacksGate, modId, "custom_tab.on_render", SafeInvokeCustomPageRender,
        callbacks.on_render, page_id.c_str(), &context, user_data);
}

ModRegistry& ModRegistry::Instance() {
    static auto* s_instance = new ModRegistry;
    return *s_instance;
}

// 清空全部已注册 Mod 并递增版本号
// Clear all registered mods and bump the revision counter
void ModRegistry::Clear() {
    LayerSnapshot retiredSnapshot;
    // 移除的记录在解锁后析构；最后一个模块引用若在锁内释放，DLL_PROCESS_DETACH 会在宿主锁内运行。
    // Removed records are destroyed after unlocking; dropping the last module reference under the locks would run DLL_PROCESS_DETACH there.
    std::vector<std::shared_ptr<void>> released;
    std::vector<RegisteredMod> mods;
    std::vector<RegisteredOverlayLayer> layers;
    std::vector<std::shared_ptr<CallbackGate>> retired_gates;
    decltype(m_mod_custom_pages) oldPages;
    decltype(m_tab_custom_pages) oldTabs;
    ActiveCustomPage page;
    std::vector<ActiveCustomPage> exits;
    {
        std::lock_guard serial(m_hotkey_mutex);
        std::lock_guard<std::mutex> lock(m_mutex);
        RemoveHotkeysLocked(nullptr, released);
        mods.swap(m_mods);
        for (const auto& mod : mods) CloseAdmission(mod.callbacksGate);
        m_storedEnableStatesPending = false;
        retiredSnapshot = std::move(m_presentLayersSnapshot);
        layers.swap(m_overlay_layers);
        for (const auto& layer : layers) {
            CloseAdmission(layer.callbackGate);
            if (layer.callbackGate) retired_gates.push_back(layer.callbackGate);
        }
        ChartStore::Instance().Clear();
        RemoveToastsLocked(nullptr);
        m_dialogs.clear();
        m_dialog_results.clear();
        page = std::exchange(m_custom_page, {});
        exits.swap(m_pending_page_exits);
        m_custom_page_thread = 0;
        oldPages.swap(m_mod_custom_pages);
        oldTabs.swap(m_tab_custom_pages);
        m_visible_key_pool.clear();
        ++m_revision;
    }
    // 回调门控在锁外拆除：等待进行中的回调结束，返回后旧回调不再进入。
    // Callback gates are retired outside the locks: wait for in-flight callbacks; no old callback enters after this returns.
    for (const auto& mod : mods) RetireCallback(mod.callbacksGate);
    for (const auto& gate : retired_gates) RetireCallback(gate);
}

// 注册（或同名替换）一个 Mod；先校验 ABI 版本与 mod_id 合法性
// Register (or replace) a mod after validating its ABI version and mod_id
bool ModRegistry::RegisterMod(const CrimsonModRegistration* reg, std::uint64_t* owner) {
    if (!reg) return false;
    // ABI 不匹配直接拒绝，避免结构体布局被误读
    // Reject on ABI mismatch so the struct layout is never misinterpreted
    if (reg->abi_version != CRIMSON_MOD_SETTINGS_ABI_VERSION) {
        LogWarn("Skipping mod registration due to ABI mismatch (expected %u, got %u)",
                CRIMSON_MOD_SETTINGS_ABI_VERSION, reg->abi_version);
        return false;
    }
    if (reg->struct_size != sizeof(CrimsonModRegistration)) return false;
    // mod_id 为空或含非法字符时拒绝
    // Reject an empty or invalid mod_id
    if (!reg->mod_id || !SafeModId(reg->mod_id)) {
        LogWarn("Skipping mod registration because mod_id is invalid or empty");
        return false;
    }

    std::vector<std::shared_ptr<void>> released;
    decltype(m_mod_custom_pages)::node_type oldPage;
    decltype(m_tab_custom_pages)::node_type oldTabs;
    ActiveCustomPage oldActivePage;
    std::shared_ptr<CallbackGate> previousGate;
    std::unique_lock serial(m_hotkey_mutex);
    RegisteredMod mod;
    mod.mod_id = reg->mod_id;
    mod.fallback_name = SafeStr(reg->fallback_name ? reg->fallback_name : reg->mod_id);
    mod.mod_name = mod.fallback_name;
    mod.mod_version = SafeStr(reg->mod_version);
    mod.mod_author = SafeStr(reg->mod_author);
    mod.has_homepage = (reg->has_homepage != 0);
    mod.user_data = reg->user_data;
    // 依次从注册结构中的任意可用回调提取所属模块，避免只注册页签或保存回调的原生模组缺少 callbackModule
    // Resolve the owning module from any available registration callback so native mods without get_tab_content/get_mod_info still retain callbackModule
    void (*moduleProbe)() = nullptr;
    for (const void* fn : {
             reinterpret_cast<const void*>(reg->get_tab_content),
             reinterpret_cast<const void*>(reg->get_mod_info),
             reinterpret_cast<const void*>(reg->get_tabs),
             reinterpret_cast<const void*>(reg->get_homepage),
             reinterpret_cast<const void*>(reg->on_setting_changed),
             reinterpret_cast<const void*>(reg->on_item_activated),
             reinterpret_cast<const void*>(reg->on_button_clicked),
             reinterpret_cast<const void*>(reg->reset_defaults),
             reinterpret_cast<const void*>(reg->on_save_config),
             reinterpret_cast<const void*>(reg->on_custom_row_render),
             reinterpret_cast<const void*>(reg->on_custom_row_input),
             reinterpret_cast<const void*>(reg->on_custom_row_enter),
             reinterpret_cast<const void*>(reg->on_custom_row_exit),
         }) {
        if (fn) {
            std::memcpy(&moduleProbe, &fn, sizeof(moduleProbe));
            break;
        }
    }
    mod.callbackModule = RetainCallbackModule(moduleProbe);
    mod.get_mod_info = reg->get_mod_info;
    mod.get_tabs = reg->get_tabs;
    mod.get_tab_content = reg->get_tab_content;
    mod.get_homepage = reg->get_homepage;
    mod.on_setting_changed = reg->on_setting_changed;
    mod.on_item_activated = reg->on_item_activated;
    mod.on_button_clicked = reg->on_button_clicked;
    mod.reset_defaults = reg->reset_defaults;
    mod.on_save_config = reg->on_save_config;
    mod.on_custom_row_enter = reg->on_custom_row_enter;
    mod.on_custom_row_exit = reg->on_custom_row_exit;
    mod.on_custom_row_render = reg->on_custom_row_render;
    mod.on_custom_row_input = reg->on_custom_row_input;
    // 注册时应用玩家保存的启停选择，禁用的模组从一开始就保持禁用。
    // Apply the player's stored enable choice at registration so a disabled mod starts disabled.
    mod.enabled = !CanDisableMod(mod.mod_id) || HostConfigStore::Instance().IsModEnabled(mod.mod_id);

    std::unique_lock lock(m_mutex);
    if (mod.mod_id != kHostModId && IdEqualsIgnoreCase(mod.mod_id, kHostModId)) return false;
    if (std::any_of(m_mods.begin(), m_mods.end(), [&](const auto& entry) {
            return entry.mod_id != mod.mod_id && IdEqualsIgnoreCase(entry.mod_id, mod.mod_id);
        })) return false;
    mod.registration_id = mod.load_revision = ++m_nextLoadRevision;
    // 每个注册代次拥有独立的保存门控，同名重注册时换新。
    // Each registration generation owns its own save gate, replaced on same-id re-registration.
    mod.save_gate = std::make_shared<ModSaveGate>();
    mod.callbacksGate = std::make_shared<CallbackGate>();
    bool replaced = false;
    for (auto& existing : m_mods) {
        if (existing.mod_id == mod.mod_id) {
            if (owner) {
                if (*owner == 0 || *owner != existing.owner_handle) return false;
                mod.owner_handle = *owner;
            } else if (existing.owner_handle || existing.user_data != mod.user_data ||
                       existing.callbackModule != mod.callbackModule) {
                return false;
            }
            RemoveHotkeysLocked(&mod.mod_id, released);
            // 同名重注册时保留已登记的按钮/激活回调
            // Preserve previously registered button/activated handlers on re-registration
            mod.button_handlers = std::move(existing.button_handlers);
            mod.activated_handlers = std::move(existing.activated_handlers);
            // 旧记录的模块引用在解锁后释放。
            // The old record's module reference is released after unlocking.
            released.push_back(std::move(existing.callbackModule));
            released.push_back(std::move(existing.discard_handler));
            // 与图标一致，重新注册时清除图表。
            // Like icons, charts are cleared on re-registration.
            ChartStore::Instance().RemoveMod(mod.mod_id);
            RemoveToastsLocked(&mod.mod_id);
            // 启停监听与重启标志同样保留。
            // The enable listener and restart flag are preserved as well.
            mod.on_enabled_changed = existing.on_enabled_changed;
            mod.enabled_user_data = existing.enabled_user_data;
            mod.enabledCallbackModule = std::move(existing.enabledCallbackModule);
            mod.enable_requires_restart = existing.enable_requires_restart;
            previousGate = existing.callbacksGate;
            CloseAdmission(previousGate);
            oldPage = m_mod_custom_pages.extract(mod.mod_id);
            oldTabs = m_tab_custom_pages.extract(mod.mod_id);
            if (m_custom_page.mod_id == mod.mod_id) oldActivePage = std::exchange(m_custom_page, {});
            existing = std::move(mod);
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        if (owner) {
            if (*owner) return false;
            mod.owner_handle = mod.registration_id;
            *owner = mod.owner_handle;
        }
        m_mods.push_back(std::move(mod));
    }
    ++m_revision;
    lock.unlock();
    serial.unlock();
    RetireCallback(previousGate);
    return true;
}

std::shared_ptr<ModSaveGate> ModRegistry::FindSaveGate(const std::string& mod_id) const {
    std::lock_guard lock(m_mutex);
    for (const auto& mod : m_mods) if (mod.mod_id == mod_id) return mod.save_gate;
    return {};
}

// 注销 Mod，并级联清理其叠加层、自定义页面与可见项快照
// Unregister a mod and cascade-clean its overlay layers, custom page and visible-item snapshot
bool ModRegistry::UnregisterMod(const std::string& mod_id, std::uint64_t owner) {
    LayerSnapshot retiredSnapshot;
    // 移除的记录在解锁后析构；最后一个模块引用若在锁内释放，DLL_PROCESS_DETACH 会在宿主锁内运行。
    // Removed records are destroyed after unlocking; dropping the last module reference under the locks would run DLL_PROCESS_DETACH there.
    std::vector<std::shared_ptr<void>> released;
    std::vector<RegisteredOverlayLayer> retired_layers;
    std::vector<std::shared_ptr<CallbackGate>> retired_gates;
    std::vector<ActiveCustomPage> retired_pages;
    RegisteredMod retired_mod;
    const auto save_gate = FindSaveGate(mod_id);
    if (!save_gate) return false;
    std::unique_lock transaction(save_gate->serialize);
    std::unique_lock serial(m_hotkey_mutex);
    std::unique_lock lock(m_mutex);
    const auto active = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& mod) {
        return mod.mod_id == mod_id;
    });
    if (active == m_mods.end() || active->owner_handle != owner || active->save_gate != save_gate) return false;
    // 先完成卸钩，失败时保留注册与回调状态以供重试。
    // Remove hooks first and retain the registration and callback state on failure for retry.
    lock.unlock();
    cmm::hook::FrameCaptureService::Instance().CancelForMod(mod_id.c_str());
    if (!hook::ManagedHookManager::Instance().RemoveModHooks(mod_id)) return false;
    lock.lock();
    RemoveHotkeysLocked(&mod_id, released);
    std::erase_if(m_dialogs, [&](const auto& d) { return d->mod_id == mod_id; });
    std::erase_if(m_dialog_results, [&](const auto& d) { return d.first->mod_id == mod_id; });
    CloseAdmission(active->callbacksGate);
    retired_mod = std::move(*active);
    m_mods.erase(active);
    auto oldPage = m_mod_custom_pages.extract(mod_id);
    auto oldTabs = m_tab_custom_pages.extract(mod_id);
    retiredSnapshot = std::move(m_presentLayersSnapshot);
    std::erase_if(m_overlay_layers, [&](RegisteredOverlayLayer& l) {
        if (l.mod_id != mod_id) return false;
        if (l.callbackGate) { CloseAdmission(l.callbackGate); retired_gates.push_back(l.callbackGate); }
        retired_layers.push_back(std::move(l));
        return true;
    });
    std::erase_if(m_pending_page_exits, [&](ActiveCustomPage& page) {
        if (page.mod_id != mod_id) return false;
        retired_pages.push_back(std::move(page));
        return true;
    });
    ChartStore::Instance().RemoveMod(mod_id);
    ModLogStore::Instance().CloseMod(mod_id);
    RemoveToastsLocked(&mod_id);
    if (m_custom_page.active && m_custom_page.mod_id == mod_id) {
        retired_pages.push_back(std::move(m_custom_page));
        m_gameControls = false;
        m_custom_page = {};
    }
    if (m_visible_items_mod_id == mod_id) {
        m_visible_items_mod_id.clear();
        m_visible_items.clear();
    }
    m_visible_key_pool.erase(mod_id);
    ++m_revision;
    lock.unlock();
    ModPersistenceStore::Instance().EndRegistration(mod_id);
    serial.unlock();
    transaction.unlock();
    RetireCallback(retired_mod.callbacksGate);
    for (const auto& gate : retired_gates) RetireCallback(gate);
    return true;
}

// 按需加载 Mod 列表展示所需的名称/描述（按语言缓存，避免重复调用 Mod）
// Lazily load mod-list name/description per language (cached to avoid repeated mod calls)
void ModRegistry::EnsureModListInfoLoaded(const std::string& lang_code) {
    // 待加载项先在锁内收集，之后在锁外调用 Mod 回调
    // Pending entries are collected under the lock, then invoked outside it
    struct Pending {
        std::string mod_id;
        std::uint64_t load_revision = 0;
        CrimsonModGetInfoFn fn = nullptr;
        void* user_data = nullptr;
        std::shared_ptr<void> callbackModule;
        std::shared_ptr<CallbackGate> callbackGate;
    };
    std::vector<Pending> todo;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (!m.info_loaded || m.info_lang_code != lang_code) {
                if (m.get_mod_info) {
                    todo.push_back({ m.mod_id, m.load_revision, m.get_mod_info, m.user_data, m.callbackModule, m.callbacksGate });
                }
            }
        }
    }

    // 在锁外调用 get_mod_info，再回锁写入结果，避免回调重入死锁
    // Invoke get_mod_info outside the lock, then write results back under the lock to avoid deadlock on re-entry
    for (const auto& p : todo) {
        CallbackScope scope(p.callbackGate);
        if (!scope.entered) continue;
        CrimsonModInfo info{};
        if (InvokeModCallback(p.mod_id, "get_mod_info", SafeInvokeGetInfo, p.fn, lang_code.c_str(), &info, p.user_data)) {
            std::string name = SafeStr(info.mod_name);
            std::string desc = SafeStr(info.mod_description);
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& m : m_mods) {
                if (m.mod_id == p.mod_id && m.load_revision == p.load_revision) {
                    m.load_revision = ++m_nextLoadRevision;
                    if (!name.empty()) m.mod_name = std::move(name);
                    m.mod_description = std::move(desc);
                    m.info_loaded = true;
                    m.info_lang_code = lang_code;
                    ++m_revision;
                    break;
                }
            }
        }
    }
}

// 列表选中项只预加载主页与页签描述，不加载各页签的设置内容。
// Selecting a list entry preloads only homepage and tab descriptors, leaving tab settings lazy.
std::string ModRegistry::GetModHomepageUrl(const std::string& mod_id, const std::string& lang_code) {
    std::size_t index = SIZE_MAX;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (std::size_t i = 0; i < m_mods.size(); ++i) {
            const auto& mod = m_mods[i];
            if (mod.mod_id != mod_id) continue;
            if (!mod.get_homepage) return {};
            if (mod.homepage.loaded && mod.homepage.loaded_lang_code == lang_code) return mod.homepage.url;
            index = i;
            break;
        }
    }
    if (index == SIZE_MAX) return {};
    EnsureModTabsLoaded(index, lang_code);
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod : m_mods) {
        if (mod.mod_id == mod_id && mod.homepage.loaded_lang_code == lang_code) return mod.homepage.url;
    }
    return {};
}

// 按需加载某个 Mod 的页签列表与主页信息（按语言缓存）
// Lazily load a mod's tab list and homepage info per language
void ModRegistry::EnsureModTabsLoaded(std::size_t mod_index, const std::string& lang_code) {
    std::string mod_id;
    std::uint64_t registration_id = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return;
        mod_id = m_mods[mod_index].mod_id;
        registration_id = m_mods[mod_index].registration_id;
    }
    EnsureModTabsLoadedFor(mod_id, registration_id, lang_code);
}

void ModRegistry::EnsureModTabsLoadedFor(const std::string& mod_id, std::uint64_t registration_id, const std::string& lang_code) {
    std::uint64_t load_revision = 0;
    bool has_homepage = false;
    CrimsonModGetTabsFn fn = nullptr;
    CrimsonModGetHomepageFn home_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    bool need_tabs = false;
    bool need_home = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) {
            return m.mod_id == mod_id && m.registration_id == registration_id;
        });
        if (it == m_mods.end()) return;
        const auto& m = *it;
        load_revision = m.load_revision;
        has_homepage = m.has_homepage;
        fn = m.get_tabs;
        home_fn = m.get_homepage;
        user_data = m.user_data;
        callbackModule = m.callbackModule;
        callbackGate = m.callbacksGate;
        need_tabs = (!m.tabs_loaded || m.tabs_lang_code != lang_code);
        // 外部链接可以独立提供；has_homepage 只控制是否插入简介页签。
        // External links may be supplied independently; has_homepage only controls the introduction tab.
        need_home = home_fn && (!m.homepage.loaded || m.homepage.loaded_lang_code != lang_code);
    }

    if (!need_tabs && !need_home) return;

    RegisteredHomepage hp{};
    bool hp_ok = false;
    if (need_home && home_fn) {
        CrimsonModHomepage c_hp{};
        // 失败也缓存空主页，避免浏览器提示每帧重复调用失败的模组回调。
        // Cache an empty homepage on failure too, avoiding a failed callback on every keyguide frame.
        hp.loaded = true;
        hp.loaded_lang_code = lang_code;
        hp_ok = true;
        CallbackScope scope(callbackGate);
        if (!scope.entered) return;
        if (InvokeModCallback(mod_id, "get_homepage", SafeInvokeGetHomepage, home_fn, lang_code.c_str(), &c_hp, user_data)) {
            hp.title = SafeStr(c_hp.title);
            hp.summary = SafeStr(c_hp.summary);
            hp.author = SafeStr(c_hp.author);
            hp.version = SafeStr(c_hp.version);
            hp.url = NormalizeHomepageUrl(c_hp.url);
        }
    }

    std::vector<RegisteredTab> new_tabs;
    bool tabs_ok = false;
    if (need_tabs) {
        // 有主页的 Mod 自动在最前面插入合成的 __homepage__ 页签
        // Mods with a homepage get a synthetic __homepage__ tab prepended
        if (has_homepage) {
            RegisteredTab htab;
            htab.key = "__homepage__";
            htab.title = (hp_ok && !hp.title.empty()) ? hp.title : LocalizedHomepageTabTitle(lang_code);
            htab.is_homepage = true;
            htab.content_loaded = true;
            htab.loaded_lang_code = lang_code;
            new_tabs.push_back(std::move(htab));
        }

        if (fn) {
            CrimsonModTabList c_list{};
            // 只有回调成功且返回结构合法才算加载成功；瞬时故障不缓存，下次访问重试。
            // Only a successful callback with a valid structure counts as loaded; transient failures are not cached and are retried on the next access.
            CallbackScope scope(callbackGate);
            if (!scope.entered) return;
            const bool invoked = InvokeModCallback(mod_id, "get_tabs", SafeInvokeGetTabs, fn, lang_code.c_str(), &c_list, user_data) != 0;
            if (invoked && (c_list.tab_count == 0 || c_list.tabs)) {
                // 页签数量硬上限 7，防止恶意 Mod 夸大
                // Hard cap of 7 tabs to guard against malicious mods
                const std::uint32_t count = std::min<std::uint32_t>(c_list.tab_count, 7u);
                std::unordered_set<std::string> seen_keys;
                bool keys_ok = true;
                for (std::uint32_t t = 0; t < count; ++t) {
                    RegisteredTab rt;
                    rt.key = c_list.tabs[t].key ? SafeStr(c_list.tabs[t].key) : std::format("tab_{}", t);
                    // 页签 key 必须通过 INI 名校验、保持唯一且不占用保留字，否则整份列表视为非法。
                    // A tab key must pass INI-name validation, stay unique and avoid reserved words, otherwise the whole list is invalid.
                    if (!SafeIniName(rt.key) || rt.key == "__homepage__" || !seen_keys.insert(rt.key).second) {
                        keys_ok = false;
                        break;
                    }
                    rt.title = c_list.tabs[t].title ? SafeStr(c_list.tabs[t].title) : rt.key;
                    new_tabs.push_back(std::move(rt));
                }
                tabs_ok = keys_ok;
            }
        } else {
            // 没有 get_tabs 回调的 Mod 没有页签可拉取，直接标记已加载。
            // A mod without a get_tabs callback has no tabs to fetch, so mark it loaded directly.
            tabs_ok = true;
        }
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id || m.load_revision != load_revision) continue;
        m.load_revision = ++m_nextLoadRevision;
        if (hp_ok) {
            m.homepage = std::move(hp);
            if (!m.homepage.author.empty()) m.mod_author = m.homepage.author;
            if (!m.homepage.version.empty()) m.mod_version = m.homepage.version;
        }
        if (tabs_ok) {
            m.tabs = std::move(new_tabs);
            m.tabs_loaded = true;
            m.tabs_lang_code = lang_code;
        }
        ++m_revision;
        break;
    }
}

// 按需加载某个页签的分区/条目内容，解析校验通过后写回缓存
// Lazily load one tab's sections/items, validate them, then write back into the cache
void ModRegistry::EnsureTabContentLoaded(std::size_t mod_index, std::size_t tab_index, const std::string& lang_code) {
    std::string mod_id, tab_key;
    std::uint64_t registration_id = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return;
        const auto& m = m_mods[mod_index];
        if (tab_index >= m.tabs.size()) return;
        mod_id = m.mod_id;
        registration_id = m.registration_id;
        tab_key = m.tabs[tab_index].key;
    }
    EnsureTabContentLoadedFor(mod_id, registration_id, tab_key, lang_code);
}

void ModRegistry::EnsureTabContentLoadedFor(const std::string& mod_id, std::uint64_t registration_id, const std::string& tab_key, const std::string& lang_code) {
    std::uint64_t load_revision = 0;
    CrimsonModGetTabContentFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto modIt = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) {
            return m.mod_id == mod_id && m.registration_id == registration_id;
        });
        if (modIt == m_mods.end()) return;
        const auto& m = *modIt;
        const auto tabIt = std::find_if(m.tabs.begin(), m.tabs.end(), [&](const auto& t) { return t.key == tab_key; });
        if (tabIt == m.tabs.end()) return;
        const auto& t = *tabIt;
        if (t.is_homepage || (t.content_loaded && t.loaded_lang_code == lang_code)) return;
        if (!m.get_tab_content) return;
        load_revision = m.load_revision;
        fn = m.get_tab_content;
        user_data = m.user_data;
        callbackModule = m.callbackModule;
        callbackGate = m.callbacksGate;
    }

    CrimsonModTabContent c_content{};
    CallbackScope scope(callbackGate);
    if (!scope.entered) return;
    if (!InvokeModCallback(mod_id, "get_tab_content", SafeInvokeGetTabContent, fn, tab_key.c_str(), lang_code.c_str(), &c_content, user_data)) return;

    std::vector<RegisteredSection> parsed;
    // 解析失败（非法数据）时放弃本次加载并告警
    // Abort this load and warn when parsing fails (invalid data)
    if (!ParseSections(c_content, parsed)) {
        LogWarn("Invalid tab content returned for %s/%s", mod_id.c_str(), tab_key.c_str());
        return;
    }

    // 存储值在锁外读取（来自内存缓存），锁内套用，变更通知在锁外发送。
    // Stored values are read outside the lock (from the memory cache), applied under it and notified outside it.
    const auto stored = ReadStoredTab(mod_id, tab_key);
    std::vector<StoredChange> changes;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& m : m_mods) {
            if (found || m.mod_id != mod_id || m.load_revision != load_revision) continue;
            for (auto& t : m.tabs) {
                if (t.key == tab_key) {
                    for (auto& section : parsed)
                        for (auto& item : section.items) ApplyTableCellStyles(m, tab_key, item);
                    ApplyStoredValues(m, tab_key, parsed, stored.get(), changes);
                    m.load_revision = ++m_nextLoadRevision;
                    t.sections = std::move(parsed);
                    t.content_loaded = true;
                    t.loaded_lang_code = lang_code;
                    ++m_revision;
                    changed_fn = m.on_setting_changed;
                    user_data = m.user_data;
                    callbackModule = m.callbackModule;
                    callbackGate = m.callbacksGate;
                    found = true;
                    break;
                }
            }
        }
    }
    if (found) NotifyStoredChanges(callbackGate, mod_id, changed_fn, user_data, changes);
}

// 使指定页签（tab_key 为空表示全部）的缓存失效，下次访问时重新向 Mod 拉取
// Invalidate the cached content of the given tab (empty tab_key = all) so it is re-fetched from the mod next time
bool ModRegistry::RefreshTab(const std::string& mod_id, const std::string& tab_key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        if (tab_key.empty()) {
            m.load_revision = ++m_nextLoadRevision;
            m.tabs_loaded = false;
            m.homepage.loaded = false;
            for (auto& t : m.tabs) t.content_loaded = false;
            ++m_revision;
            return true;
        }
        for (auto& t : m.tabs) {
            if (t.key == tab_key) {
                m.load_revision = ++m_nextLoadRevision;
                t.content_loaded = false;
                if (t.is_homepage) m.homepage.loaded = false;
                ++m_revision;
                return true;
            }
        }
        return false;
    }
    return false;
}

// 标记所有 Mod 的列表信息为未加载，强制下次重新拉取
// Mark every mod's list info as stale so it is re-fetched next time
void ModRegistry::RefreshModList() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        m.load_revision = ++m_nextLoadRevision;
        m.info_loaded = false;
    }
    ++m_revision;
}

// 策略归 Mod 所有，深拷贝列表并跨页签延迟加载和刷新保留。
// Policies belong to the mod, deep-copy lists and survive lazy tab loading and refresh.
bool ModRegistry::SetBindingFilter(const std::string& mod_id,const std::string& tab_key,const std::string& item_key,const CrimsonBindingFilter* filter) {
    if (!SafeModId(mod_id) || !SafeIniName(item_key) || (!tab_key.empty() && !SafeIniName(tab_key))) return false;
    BindingFilter owned;
    if (filter && !BindingFilter::Copy(*filter,owned)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod:m_mods) if (mod.mod_id==mod_id) {
        const auto key=tab_key+"\n"+item_key;
        if (filter) mod.binding_filters[key]=std::move(owned); else mod.binding_filters.erase(key);
        ++m_revision;
        return true;
    }
    return false;
}

BindingFilter ModRegistry::GetBindingFilter(const std::string& mod_id,const std::string& tab_key,const std::string& item_key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod:m_mods) if (mod.mod_id==mod_id) return FindBindingFilter(mod,tab_key,item_key);
    return {};
}

bool ModRegistry::SetTabActions(const std::string& mod_id, const std::string& tab, const CrimsonTabAction* actions, std::uint32_t count) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || count > 4 || (count && !actions)) return false;
    std::vector<TabAction> copy;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& action = actions[i];
        const auto vk = action.keyboard_vk, pad = action.gamepad_button;
        if (!action.key || !SafeIniName(action.key) || !action.label || !*action.label ||
            strnlen(action.label, 257) > 256 || (!vk && !pad) ||
            vk > 255 || (pad && ((pad & (pad - 1)) || (pad & ~(0xf3f0u | CRIMSON_GAMEPAD_TOUCHPAD)))) ||
            (vk && vk < VK_BACK) || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
            (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LWIN || vk == VK_RWIN ||
            (vk >= VK_LEFT && vk <= VK_DOWN) || vk == 'W' || vk == 'A' || vk == 'S' || vk == 'D' ||
            vk == VK_F5 || ((vk == VK_ESCAPE) != (pad == XINPUT_GAMEPAD_B))) return false;
        for (const auto& other : copy)
            if (other.key == action.key || (vk && other.keyboard_vk == vk) || (pad && other.gamepad_button == pad)) return false;
        copy.push_back({action.key, action.label, vk, pad, action.enabled != 0});
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        if (count) mod.tab_actions[tab] = std::move(copy);
        else mod.tab_actions.erase(tab);
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetModKeyHints(const std::string& mod_id, const CrimsonKeyHint* hints, std::uint32_t count) {
    if (!SafeModId(mod_id) || count > CRIMSON_KEY_HINT_MAX_COUNT || (count && !hints)) return false;
    std::vector<KeyHint> copy;
    copy.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& hint = hints[i];
        if (!hint.key || !SafeIniName(hint.key) || !hint.label || !*hint.label ||
            strnlen(hint.label, CRIMSON_KEY_HINT_MAX_LABEL_BYTES + 1) > CRIMSON_KEY_HINT_MAX_LABEL_BYTES ||
            (!hint.keyboard_vk && !hint.gamepad_button) ||
            (hint.keyboard_vk && (hint.keyboard_vk & 0xFFu) == 0u)) return false;
        for (const auto& other : copy)
            if (other.key == hint.key || (hint.keyboard_vk && other.keyboard_vk == hint.keyboard_vk) ||
                (hint.gamepad_button && other.gamepad_button == hint.gamepad_button)) return false;
        copy.push_back({hint.key, hint.label, hint.keyboard_vk, hint.gamepad_button});
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        mod.key_hints = std::move(copy);
        ++m_revision;
        return true;
    }
    return false;
}

std::vector<KeyHint> ModRegistry::GetModKeyHints(const std::string& mod_id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        if (ModDisabledLocked(mod.mod_id)) return {};
        return mod.key_hints;
    }
    return {};
}

bool ModRegistry::ScrollTab(const std::string& mod_id, const std::string& tab, CrimsonTabScrollMode mode, float offset) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || mode < CRIMSON_SCROLL_OFFSET || mode > CRIMSON_SCROLL_STOP_FOLLOWING ||
        (mode == CRIMSON_SCROLL_OFFSET && (!std::isfinite(offset) || offset < 0))) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        // 允许懒加载页签预先提交请求，限制数量以避免错误键无限积累。
        // Allow requests before lazy tab loading, with a bound to prevent unlimited accumulation of incorrect keys.
        if (!mod.tab_scroll.contains(tab) && mod.tab_scroll.size() >= 64) return false;
        auto& scroll = mod.tab_scroll[tab];
        if (!scroll.identity) scroll.identity = ++m_nextScrollIdentity;
        scroll.Request(mode, offset);
        return true;
    }
    return false;
}

bool ModRegistry::GetTabScroll(const std::string& mod_id, const std::string& tab, CrimsonTabScrollState& state) const {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || state.struct_size != sizeof(state)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod : m_mods) if (mod.mod_id == mod_id) {
        state = {sizeof(state)};
        const auto found = mod.tab_scroll.find(tab);
        if (found != mod.tab_scroll.end()) {
            const auto& scroll = found->second;
            state.offset = scroll.position; state.maximum = scroll.maximum; state.viewport = scroll.viewport;
            state.visible = scroll.identity == m_visibleScrollIdentity;
            state.at_bottom = scroll.atBottom; state.following = scroll.follow && scroll.atBottom;
            state.initialized = scroll.initialized;
        }
        return true;
    }
    return false;
}

void ModRegistry::ResolveTabScroll(const std::string& mod_id, const std::string& tab, float height, float maximum,
                                   std::uint64_t& identity, float& position, float& target) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visibleScrollIdentity = 0;
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto found = mod.tab_scroll.find(tab);
        if (found == mod.tab_scroll.end()) break;
        auto& scroll = found->second;
        scroll.Resolve(height, maximum, identity != scroll.identity, position, target);
        identity = m_visibleScrollIdentity = scroll.identity;
        return;
    }
    identity = 0;
}

bool ModRegistry::SetTabManaged(const std::string& mod_id, const std::string& tab, bool managed) {
    if (!SafeModId(mod_id) || !SafeIniName(tab)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        if (managed) mod.managed_tabs.insert(tab); else mod.managed_tabs.erase(tab);
        // 政策变更不能清除其他页签或此前产生的未保存修改。
        // Changing policy must not clear other tabs' changes or an existing unsaved state.
        ++m_revision;
        return true;
    }
    return false;
}

std::vector<TabAction> ModRegistry::GetTabActions(const std::string& mod_id, const std::string& tab) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto found = mod.tab_actions.find(tab);
        if (found != mod.tab_actions.end()) return found->second;
    }
    return {};
}

bool ModRegistry::InvokeTabAction(const std::string& mod_id, const std::string& tab, const std::string& key) {
    CrimsonModOnButtonClickedFn callback = nullptr;
    void* user = nullptr;
    std::shared_ptr<void> module;
    std::shared_ptr<CallbackGate> callbackGate;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& mod : m_mods) if (mod.mod_id == mod_id) {
            if (std::none_of(mod.tabs.begin(), mod.tabs.end(), [&](const auto& page) { return page.key == tab; })) return false;
            const auto found = mod.tab_actions.find(tab);
            if (found == mod.tab_actions.end() || std::none_of(found->second.begin(), found->second.end(),
                [&](const auto& action) { return action.key == key && action.enabled; })) return false;
            callback = mod.on_button_clicked; user = mod.user_data; module = mod.callbackModule;
            callbackGate = mod.callbacksGate;
            break;
        }
    }
    if (!callback) return false;
    InvokeRegistered(callbackGate, mod_id, "tab_action", SafeInvokeButtonClicked, callback, tab.c_str(), key.c_str(), user);
    return true;
}

bool ModRegistry::SetItemPresentation(const std::string& mod_id, const std::string& tab, const std::string& key, std::uint32_t flags) {
    constexpr std::uint32_t supported = CRIMSON_PRESENTATION_ACTION_ROW |
        CRIMSON_PRESENTATION_DESCRIPTION_BELOW | CRIMSON_PRESENTATION_RESERVE_ICON_SPACE;
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key) || (flags & ~supported)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        if (flags) mod.item_presentations[id] = flags; else mod.item_presentations.erase(id);
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) item.presentation = flags;
        ++m_revision;
        return true;
    }
    return false;
}

// 标志按页签与条目键保存，条目尚未加载时也可预先设置。
// Flags are stored by tab and item key, so they may be set before the item is first loaded.
bool ModRegistry::SetItemRadial(const std::string& mod_id, const std::string& tab, const std::string& key, std::uint32_t flags) {
    constexpr std::uint32_t supported = CRIMSON_RADIAL_HIDE | CRIMSON_RADIAL_PIN | CRIMSON_RADIAL_ONLY;
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key) || (flags & ~supported) ||
        ((flags & CRIMSON_RADIAL_HIDE) && (flags & CRIMSON_RADIAL_ONLY))) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        if (flags) mod.item_radial_flags[id] = flags; else mod.item_radial_flags.erase(id);
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) item.radial_flags = flags;
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetItemRadialOptions(const std::string& mod_id, const std::string& tab, const std::string& key, const CrimsonRadialItemOptions* options) {
    constexpr std::uint32_t supported = CRIMSON_RADIAL_HIDE | CRIMSON_RADIAL_PIN | CRIMSON_RADIAL_ONLY;
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key)) return false;
    std::uint32_t flags = 0;
    RadialItemConfig cfg;
    if (options) {
        if (options->struct_size != sizeof(CrimsonRadialItemOptions)) return false;
        flags = options->flags;
        if ((flags & ~supported) || ((flags & CRIMSON_RADIAL_HIDE) && (flags & CRIMSON_RADIAL_ONLY))) return false;
        if (options->state_mode > CRIMSON_RADIAL_STATE_MULTI) return false;
        if (options->is_active < -1 || options->is_active > 1) return false;
        cfg.state_mode = options->state_mode;
        cfg.is_active = options->is_active;
        if (cfg.state_mode == CRIMSON_RADIAL_STATE_MULTI) {
            if (!options->states || options->state_count == 0 || options->state_count > 64u) return false;
            cfg.states.reserve(options->state_count);
            for (std::uint32_t i = 0; i < options->state_count; ++i) {
                if (!options->states[i]) return false;
                cfg.states.emplace_back(options->states[i]);
            }
            cfg.active_state = std::clamp(options->active_state, 0, static_cast<std::int32_t>(cfg.states.size() - 1));
        } else if (cfg.state_mode == CRIMSON_RADIAL_STATE_TOGGLE) {
            if (options->state_count != 0 && (options->state_count != 2 || !options->states)) return false;
            if (options->state_count == 2) {
                if (!options->states[0] || !options->states[1]) return false;
                cfg.states = {options->states[0], options->states[1]};
            }
            cfg.active_state = options->active_state != 0 ? 1 : 0;
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        if (flags) mod.item_radial_flags[id] = flags; else mod.item_radial_flags.erase(id);
        if (cfg.state_mode != CRIMSON_RADIAL_STATE_NONE) mod.item_radial_configs[id] = cfg;
        else mod.item_radial_configs.erase(id);
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) {
                    item.radial_flags = flags;
                    item.radial_config = cfg;
                }
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetItemRadialState(const std::string& mod_id, const std::string& tab, const std::string& key, const CrimsonRadialItemState* state) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key) || !state ||
        state->struct_size != sizeof(CrimsonRadialItemState) ||
        state->is_active < -1 || state->is_active > 1) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        auto& cfg = mod.item_radial_configs[id];
        RadialItemConfig next = cfg;
        if (next.state_mode == CRIMSON_RADIAL_STATE_NONE) next.state_mode = CRIMSON_RADIAL_STATE_TOGGLE;
        if (next.state_mode == CRIMSON_RADIAL_STATE_MULTI && !next.states.empty()) {
            next.active_state = std::clamp(state->active_state, 0, static_cast<std::int32_t>(next.states.size() - 1));
        } else {
            next.active_state = state->active_state != 0 ? 1 : 0;
        }
        next.is_active = state->is_active;
        // status_text 为 nullptr 时保留已有文案，只有非空指针才替换。
        // A null status_text keeps the existing label; only a non-null pointer replaces it.
        if (state->status_text) next.status_text = state->status_text;
        // 内容未变化时不提升修订号，运行时高频采样不会触发页面重建。
        // Unchanged content keeps the revision, so high-frequency runtime sampling does not rebuild pages.
        if (next == cfg) return true;
        cfg = std::move(next);
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) item.radial_config = cfg;
        ++m_revision;
        return true;
    }
    return false;
}

bool IsRadialControlSupported(const RegisteredItem& item) noexcept {
    if (item.read_only) return false;
    switch (item.control_type) {
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER:
        case CRIMSON_CONTROL_KEYBIND:
        case CRIMSON_CONTROL_GAMEPAD_BIND: return true;
        case CRIMSON_CONTROL_BUTTON: return item.confirm_message.empty();
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON: return !item.options.empty();
        default: return false;
    }
}

bool IsItemVisibleInMenu(const RegisteredItem& item) noexcept {
    return !item.hidden && (!(item.radial_flags & CRIMSON_RADIAL_ONLY) || !IsRadialControlSupported(item));
}

bool ModRegistry::SetItemIcon(const std::string& mod_id, const std::string& tab, const std::string& key, const CrimsonItemIcon* input,
                             CrimsonFunctionIcon function) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key)) return false;
    if (function < CRIMSON_FUNCTION_ICON_NONE || function > CRIMSON_FUNCTION_ICON_CLEAR) return false;
    std::shared_ptr<ItemIcon> owned;
    if (function != CRIMSON_FUNCTION_ICON_NONE) {
        owned = std::make_shared<ItemIcon>();
        owned->function = function;
    } else if (input) {
        if (input->struct_size != sizeof(CrimsonItemIcon) || !input->pixels_rgba8 ||
            !input->width || !input->height || input->width > 256u || input->height > 256u ||
            input->stride_bytes < input->width * 4u) return false;
        const auto required = static_cast<std::uint64_t>(input->height - 1u) * input->stride_bytes + input->width * 4u;
        if (input->byte_count < required || required > SIZE_MAX) return false;
        owned = std::make_shared<ItemIcon>();
        owned->width = input->width;
        owned->height = input->height;
        owned->bgra_with_shadow.resize(static_cast<std::size_t>(input->width) * input->height * 8u);
        // [GameCSS] cdcommon_font.css:10 .font-text-main 的 #181818 阴影沿用文件图标；像素转换仅在提交图标时执行。
        // [GameCSS] cdcommon_font.css:10 .font-text-main supplies the file icon's #181818 shadow; pixel conversion occurs only when publishing an icon.
        for (std::uint32_t y = 0; y < input->height; ++y) {
            const auto* src = input->pixels_rgba8 + static_cast<std::size_t>(y) * input->stride_bytes;
            auto* dst = owned->bgra_with_shadow.data() + static_cast<std::size_t>(y) * input->width * 8u;
            auto* shadow = dst + input->width * 4u;
            for (std::uint32_t x = 0; x < input->width; ++x) {
                const unsigned alpha = src[x * 4u + 3u];
                dst[x * 4u] = static_cast<std::uint8_t>((src[x * 4u + 2u] * alpha + 127u) / 255u);
                dst[x * 4u + 1u] = static_cast<std::uint8_t>((src[x * 4u + 1u] * alpha + 127u) / 255u);
                dst[x * 4u + 2u] = static_cast<std::uint8_t>((src[x * 4u] * alpha + 127u) / 255u);
                dst[x * 4u + 3u] = static_cast<std::uint8_t>(alpha);
                shadow[x * 4u] = shadow[x * 4u + 1u] = shadow[x * 4u + 2u] = static_cast<std::uint8_t>((24u * alpha + 127u) / 255u);
                shadow[x * 4u + 3u] = static_cast<std::uint8_t>(alpha);
            }
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        const auto old = mod.item_icons.find(id);
        const auto previousBytes = old == mod.item_icons.end() ? 0u : old->second->bgra_with_shadow.size();
        const auto nextBytes = owned ? owned->bgra_with_shadow.size() : 0u;
        if (owned && ((old == mod.item_icons.end() && mod.item_icons.size() >= 4096u) ||
            mod.item_icon_bytes - previousBytes + nextBytes > 32u * 1024u * 1024u)) return false;
        if (owned && old != mod.item_icons.end() && old->second->width == owned->width &&
            old->second->height == owned->height && old->second->function == owned->function &&
            old->second->bgra_with_shadow == owned->bgra_with_shadow) return true;
        if (owned) mod.item_icons[id] = owned;
        else if (old != mod.item_icons.end()) mod.item_icons.erase(old);
        else return true;
        mod.item_icon_bytes = mod.item_icon_bytes - previousBytes + nextBytes;
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) item.icon = owned;
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetItemChart(const std::string& mod_id, const std::string& tab, const std::string& key, const CrimsonChart* chart) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& mod : m_mods) if (mod.mod_id == mod_id) {
        bool layoutChanged = false;
        if (!ChartStore::Instance().Set(mod_id, tab, key, chart, layoutChanged)) return false;
        if (layoutChanged) ++m_revision;
        return true;
    }
    return false;
}

// 提示文本在返回前复制；空指针或空串清除，同一身份重复设置即替换，内容刷新与语言切换时保留。
// Copy tooltip text before returning; null or empty clears it, the same identity replaces it, and it survives refreshes and language changes.
bool ModRegistry::SetItemTooltip(const std::string& mod_id, const std::string& tab, const std::string& key, const char* utf8_text) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key)) return false;
    std::string text = utf8_text ? std::string(utf8_text, strnlen(utf8_text, CRIMSON_ITEM_TOOLTIP_MAX_BYTES + 1u)) : std::string();
    if (text.size() > CRIMSON_ITEM_TOOLTIP_MAX_BYTES) return false;
    if (!text.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        const auto id = tab + "\n" + key;
        const auto old = mod.item_tooltips.find(id);
        if (text.empty()) {
            if (old == mod.item_tooltips.end()) return true;
            mod.item_tooltips.erase(old);
        } else {
            if (old != mod.item_tooltips.end() && old->second == text) return true;
            if (old == mod.item_tooltips.end() && mod.item_tooltips.size() >= CRIMSON_ITEM_TOOLTIP_MAX_COUNT) return false;
            mod.item_tooltips[id] = text;
        }
        for (auto& page : mod.tabs) if (page.key == tab)
            for (auto& section : page.sections) for (auto& item : section.items)
                if (item.key == key) item.tooltip = text;
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetTableCellStyles(const std::string& mod_id, const std::string& tab_key,
    const std::string& item_key, const CrimsonTableCellStyle* styles, std::uint32_t count) {
    if (mod_id.empty() || !SafeIniName(tab_key) || !SafeIniName(item_key) ||
        count > CRIMSON_TABLE_MAX_ROWS * CRIMSON_TABLE_MAX_COLUMNS || (count && !styles)) return false;
    std::vector<CrimsonTableCellStyle> owned;
    if (count) owned.assign(styles, styles + count);
    for (const auto& style : owned)
        if (style.row >= CRIMSON_TABLE_MAX_ROWS || style.column >= CRIMSON_TABLE_MAX_COLUMNS) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        const auto key = tab_key + "\n" + item_key;
        if (count) mod.table_cell_styles[key] = std::move(owned);
        else mod.table_cell_styles.erase(key);
        for (auto& tab : mod.tabs) if (tab.key == tab_key)
            for (auto& section : tab.sections)
                for (auto& item : section.items) if (item.key == item_key) ApplyTableCellStyles(mod, tab_key, item);
        ++m_revision;
        return true;
    }
    return false;
}

// 运行时彻底更新条目完整数据（类型、约束、值、标题、说明、可见性等）。
// Update an item's complete data at runtime (type, constraints, value, title, description, visibility, etc.).
bool ModRegistry::UpdateItem(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonModSettingItem& new_item) {
    if (mod_id.empty() || item_key.empty()) return false;

    CrimsonModSettingItem itemCopy = new_item;
    if (!itemCopy.key || itemCopy.key[0] == '\0') {
        itemCopy.key = item_key.c_str();
    }

    RegisteredItem parsedItem;
    if (!ParseSingleItem(itemCopy, parsedItem)) {
        LogWarn("UpdateItem: failed to parse/validate item '%s' for mod '%s'", item_key.c_str(), mod_id.c_str());
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        for (auto& t : m.tabs) {
            if (!tab_key.empty() && t.key != tab_key) continue;
            for (auto& s : t.sections) {
                for (auto& item : s.items) {
                    if (item.key == item_key) {
                        ApplyTableCellStyles(m, t.key, parsedItem);
                        // 内容完全相同（如定时重复推送）时不提升修订号，避免界面整页重建。
                        // Identical content (e.g. a periodic re-push) keeps the revision so the UI does not rebuild the page.
                        if (item == parsedItem) return true;
                        item = std::move(parsedItem);
                        ++m_revision;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}


// 同一把锁内替换条目的回调组，避免两次注册之间的中间状态。
// Replace item callbacks under one lock to avoid intermediate states between registrations.
bool ModRegistry::SetItemCallbacks(const std::string& mod_id, const std::string& item_key, const CrimsonItemCallbacks* callbacks) {
    if (mod_id.empty() || item_key.empty()) return false;
    const CrimsonItemCallbacks empty{};
    const auto& c = callbacks ? *callbacks : empty;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id) {
        if (c.on_button) mod.button_handlers[item_key] = {c.on_button, c.button_user_data};
        else mod.button_handlers.erase(item_key);
        if (c.on_activated) mod.activated_handlers[item_key] = {c.on_activated, c.activated_user_data};
        else mod.activated_handlers.erase(item_key);
        return true;
    }
    return false;
}

// 只读快照接口：返回 Mod 列表副本、数量与修订版本号（UI 轮询版本号判断是否需要重绘）
// Read-only snapshot accessors: mods copy, count and revision (UI polls the revision to know when to repaint)
std::vector<RegisteredMod> ModRegistry::GetModsSnapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_mods;
}

std::vector<RegisteredMod> ModRegistry::GetModListSnapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<RegisteredMod> result(m_mods.size());
    for (std::size_t i = 0; i < m_mods.size(); ++i) {
        const auto& source = m_mods[i];
        auto& entry = result[i];
        entry.mod_id = source.mod_id;
        entry.fallback_name = source.fallback_name;
        entry.mod_name = source.mod_name;
        entry.mod_version = source.mod_version;
        entry.mod_author = source.mod_author;
        entry.mod_description = source.mod_description;
        // 列表行按启停状态灰化并显示徽章，快照必须带上生效状态与重启标记。
        // Rows dim and show badges from the enable state, so the snapshot must carry the effective state and the restart flag.
        entry.enabled = source.enabled;
        entry.enable_requires_restart = source.enable_requires_restart;
    }
    return result;
}

// 在同一临界区按稳定标识定位并复制，避免快照期间下标变化。
// Resolve the stable identity and copy under one lock to avoid index changes during snapshotting.
bool ModRegistry::GetModSnapshot(const std::string& mod_id, std::size_t& mod_index, RegisteredMod& out) const {
    std::lock_guard lock(m_mutex);
    for (std::size_t i = 0; i < m_mods.size(); ++i) {
        if (m_mods[i].mod_id == mod_id) { mod_index = i; out = m_mods[i]; return true; }
    }
    mod_index = SIZE_MAX;
    return false;
}

bool ModRegistry::GetModSnapshot(std::size_t mod_index, RegisteredMod& out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    out = m_mods[mod_index];
    return true;
}

std::size_t ModRegistry::GetModCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_mods.size();
}

std::uint64_t ModRegistry::GetRevision() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_revision;
}

// 应用一次设置修改：校验只读与合法性、写入当前值，并在锁外同步回调 Mod
// Apply a setting change: validate read-only/value, store it, then notify the mod synchronously outside the lock
bool ModRegistry::ApplySettingChange(const std::string& mod_id,
                                     const std::string& tab_key,
                                     const std::string& item_key,
                                     const OwnedSettingValue& new_value,
                                     const OptionLabels* expected_options) {
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    std::string resolved_tab;
    CrimsonSettingValue callback_value{};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& mod : m_mods) {
            if (mod.mod_id != mod_id) continue;
            for (auto& tab : mod.tabs) {
                if (!tab_key.empty() && tab.key != tab_key) continue;
                for (auto& sec : tab.sections) {
                    for (auto& item : sec.items) {
                        if (item.key == item_key) {
                            // 选择期间选项可能被重新排列。锁内核对目标和列表后才能提交原始下标。
                            // A refresh can reorder options while the picker is open. Check the target under the same lock as the write.
                            if (expected_options && (!mod.enabled || sec.hidden || item.hidden || !item.HasOptionPicker() ||
                                                     item.options != *expected_options)) return false;
                            // 只读项或非法值直接拒绝
                            // Reject read-only items or invalid values
                            if (item.read_only || !ValidValue(item, new_value) || !AllowedBinding(mod,tab.key,item,new_value.str_val)) return false;
                            RememberRestartBaseline(mod, tab.key, item);
                            item.current_value = new_value;
                            MakeRgbOpaque(item.control_type, item.current_value);
                            if (mod.on_setting_changed) {
                                callback_value = new_value.ToC();
                                if (item.control_type == CRIMSON_CONTROL_COLOR_RGB) {
                                    callback_value.color_val = item.current_value.color_val;
                                }
                            }
                            mod.MarkEdited(tab.key);
                            ++m_revision;
                            fn = mod.on_setting_changed;
                            user_data = mod.user_data;
                            callbackModule = mod.callbackModule;
                            callbackGate = mod.callbacksGate;
                            resolved_tab = tab.key;
                            // 找到目标条目，跳出多层循环
                            // Target item found; jump out of the nested loops
                            goto found;
                        }
                    }
                }
            }
        }
        return false;
    }
// 锁已释放，以下在锁外安全回调 Mod
// Lock released; the mod callback below is invoked safely outside the lock
found:
    if (fn) {
        InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, fn, resolved_tab.c_str(), item_key.c_str(), &callback_value, user_data);
    }
    return true;
}

// 触发条目激活事件：先调用 Mod 自身的 on_item_activated，再调用注册中心登记的激活回调
// Fire the item-activated event: the mod's own on_item_activated first, then registry-registered handlers
bool ModRegistry::NotifyItemActivated(std::size_t mod_index,
                                      std::size_t tab_index,
                                      std::size_t section_index,
                                      std::size_t item_index,
                                      const char* expected_mod, const char* expected_tab, const char* expected_item) {
    std::string mod_id, tab_key, item_key;
    CrimsonModOnItemActivatedFn act_fn = nullptr;
    ItemActivatedHandler item_act{};
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        const auto& mod = m_mods[mod_index];
        if (expected_mod && mod.mod_id != expected_mod) return false;
        if (tab_index >= mod.tabs.size()) return false;
        const auto& tab = mod.tabs[tab_index];
        if (expected_tab && tab.key != expected_tab) return false;
        if (section_index >= tab.sections.size()) return false;
        const auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;
        // 下标在锁外取得时按稳定键校验，避免页面变化后通知到其他条目。
        // Indices taken outside the lock are verified by stable key so a changed page never notifies another item.
        if (expected_item && sec.items[item_index].key != expected_item) return false;
        mod_id = mod.mod_id;
        tab_key = tab.key;
        item_key = sec.items[item_index].key;
        act_fn = mod.on_item_activated;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        callbackGate = mod.callbacksGate;
        if (auto it = mod.activated_handlers.find(item_key); it != mod.activated_handlers.end()) {
            item_act = it->second;
        }
    }
    if (act_fn) InvokeRegistered(callbackGate, mod_id, "on_item_activated", SafeInvokeItemActivated, act_fn, tab_key.c_str(), item_key.c_str(), user_data);
    if (item_act.fn) InvokeRegistered(callbackGate, mod_id, "item.on_activated", SafeInvokeActivatedHandler, item_act.fn, mod_id.c_str(), tab_key.c_str(), item_key.c_str(), item_act.user_data);
    return true;
}

// 处理条目交互：delta_direction 0=激活/确认，-1=减/上一项，+1=增/下一项；按钮类控件触发点击回调
// Handle an item interaction: delta_direction 0=activate/confirm, -1=decrement/previous, +1=increment/next; button-like controls fire click callbacks
bool ModRegistry::InteractWithItem(std::size_t mod_index,
                                   std::size_t tab_index,
                                   std::size_t section_index,
                                   std::size_t item_index,
                                   int delta_direction,
                                   OwnedSettingValue* out_new_value,
                                   const char* expected_mod, const char* expected_tab, const char* expected_item, bool embedded) {
    std::string mod_id, tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonControlType ctrlType = CRIMSON_CONTROL_TOGGLE;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    CrimsonModOnButtonClickedFn btn_fn = nullptr;
    ButtonHandler btn_handler{};
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    bool value_changed = false;
    bool trigger_button = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        mod_id = mod.mod_id;
        if (expected_mod && mod_id != expected_mod) return false;
        if (tab_index >= mod.tabs.size()) return false;
        auto& tab = mod.tabs[tab_index];
        tab_key = tab.key;
        if (expected_tab && tab_key != expected_tab) return false;
        if (section_index >= tab.sections.size()) return false;
        auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;
        // 隐藏仅影响标准列表。嵌入控件仍校验页面所有者、分区、稳定键及只读状态。
        // Hidden rows stay out of the list. Embedded controls still require owner, section, key and write access.
        const bool onCanvas = embedded && mod.enabled && m_custom_page.UsesCustomCanvas() && m_custom_page.mod_id == mod_id;
        if (expected_item && (sec.hidden || (sec.items[item_index].hidden && !onCanvas) ||
                              sec.items[item_index].key != expected_item)) return false;

        auto& item = sec.items[item_index];
        // 只读项与长文本控件不参与左右交互
        // Read-only items and long-text controls do not take left/right interaction
        if (item.read_only || item.control_type == CRIMSON_CONTROL_LONG_TEXT) return false;

        item_key = item.key;
        ctrlType = item.control_type;
        changed_fn = mod.on_setting_changed;
        btn_fn = mod.on_button_clicked;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        callbackGate = mod.callbacksGate;
        if (auto it = mod.button_handlers.find(item_key); it != mod.button_handlers.end()) {
            btn_handler = it->second;
        }

        RememberRestartBaseline(mod, tab_key, item);
        switch (item.control_type) {
            // 开关：取反布尔值
            // Toggle: flip the boolean value
            case CRIMSON_CONTROL_TOGGLE: {
                item.current_value.type = CRIMSON_VALUE_BOOL;
                item.current_value.bool_val = !item.current_value.bool_val;
                value_changed = true;
                break;
            }
            // 滑杆/数字：按 step 增减，越界时回绕或钳制
            // Slider/number: step up/down by item.step, wrap or clamp at the bounds
            case CRIMSON_CONTROL_SLIDER:
            case CRIMSON_CONTROL_NUMBER: {
                int dir = (delta_direction == 0) ? 1 : (delta_direction > 0 ? 1 : -1);
                if (item.is_integer) {
                    // 整数控件全程走 double 路径，大整数的小步进不再经 float 中转丢失精度。
                    // Integer controls stay on the double path end to end, so small steps on large integers no longer lose precision through a float round-trip.
                    const double cur = static_cast<double>(item.current_value.int_val);
                    double next = AdvanceNumericStepDouble(cur, item.min_value, item.max_value, item.step, dir);
                    // delta==0 时越上界回绕到最小值，否则钳制到最大值
                    // delta==0 wraps to min_value on overflow, otherwise clamps to max_value
                    if (delta_direction==0 && cur>=static_cast<double>(item.max_value)) next=item.min_value;
                    else if (next < static_cast<double>(item.min_value)) next = item.min_value;
                    if (!std::isfinite(next)) next = static_cast<double>(item.min_value);
                    // 注册时已校验约束，这里再次钳制保证四舍五入后的转换必在 int32 范围内。
                    // Constraints were validated at registration; clamp again so the rounded conversion always fits int32.
                    next = std::clamp(next, -2147483648.0, 2147483647.0);
                    item.current_value.type = CRIMSON_VALUE_INT;
                    item.current_value.int_val = static_cast<std::int32_t>(std::llround(next));
                } else {
                    float cur = item.current_value.float_val;
                    float next = AdvanceNumericStep(cur,item.min_value,item.max_value,item.step,dir);
                    // delta==0 时越上界回绕到最小值，否则钳制到最大值
                    // delta==0 wraps to min_value on overflow, otherwise clamps to max_value
                    if (delta_direction==0 && cur>=item.max_value) next=item.min_value;
                    else if (next < item.min_value) next = item.min_value;
                    if (!std::isfinite(next)) next = item.min_value;
                    item.current_value.type = CRIMSON_VALUE_FLOAT;
                    item.current_value.float_val = next;
                }
                value_changed = true;
                break;
            }
            // 下拉/枚举按钮：循环切换选项；枚举按钮在 delta==0 时视为触发
            // Dropdown/enum-button: cycle through options; an enum-button with delta==0 acts as a trigger
            case CRIMSON_CONTROL_DROPDOWN:
            case CRIMSON_CONTROL_ENUM_BUTTON: {
                if (item.control_type == CRIMSON_CONTROL_ENUM_BUTTON && delta_direction == 0) {
                    trigger_button = true;
                    break;
                }
                if (!item.options.empty()) {
                    // 下标先规范化再以 64 位模运算循环，越界值既不会有符号溢出也不会算出负下标。
                    // Normalize the index first, then cycle with 64-bit modulo so out-of-range values can neither overflow nor produce a negative index.
                    const std::int64_t count = static_cast<std::int64_t>(item.options.size());
                    std::int64_t cur = static_cast<std::int64_t>(item.current_value.int_val) % count;
                    if (cur < 0) cur += count;
                    const std::int64_t dir = (delta_direction < 0) ? -1 : 1;
                    std::int64_t next = (cur + dir) % count;
                    if (next < 0) next += count;
                    item.current_value.type = CRIMSON_VALUE_INT;
                    item.current_value.int_val = static_cast<std::int32_t>(next);
                    value_changed = true;
                }
                break;
            }
            // 按钮：只触发点击回调，不改变值
            // Button: fires click callbacks only, value unchanged
            case CRIMSON_CONTROL_BUTTON:
                if (delta_direction != 0) return false;
                trigger_button = true;
                break;
            // 热键/手柄绑定：从轮盘激活时触发关联热键监听
            // Keybind/gamepad-bind: triggers associated hotkey listeners when activated from the wheel
            case CRIMSON_CONTROL_KEYBIND:
            case CRIMSON_CONTROL_GAMEPAD_BIND:
                if (delta_direction != 0) return false;
                break;
            // 原生排序项：方向键调整次序，点击激活切换开关状态
            // Native reorder item: arrow keys adjust order, click/activate toggles switch state
            case CRIMSON_CONTROL_REORDER_ITEM: {
                if (delta_direction == 0) {
                    item.current_value.type = CRIMSON_VALUE_BOOL;
                    item.current_value.bool_val = !item.current_value.bool_val;
                    value_changed = true;
                } else {
                    int nextIdx = item.order_index + (delta_direction < 0 ? -1 : 1);
                    nextIdx = std::clamp(nextIdx, 0, std::max(0, static_cast<int>(item.order_total - 1)));
                    item.order_index = nextIdx;
                    value_changed = true;
                }
                break;
            }
            default:
                return false;
        }
        // 有值变化时标记未保存
        // Mark unsaved changes when the value changed
        if (value_changed) {
            mod.MarkEdited(tab_key);
            ++m_revision;
        }
        updated = item.current_value;
    }

    if (out_new_value) *out_new_value = updated;

    // delta==0 表示确认/激活，额外触发一次激活事件
    // delta==0 means confirm/activate, so also fire the activated event
    if (delta_direction == 0) {
        // 锁已释放，按本次交互的键重新校验，期间被替换的条目不会收到激活事件。
        // The lock was released, so re-verify by this interaction's keys; an item replaced meanwhile gets no activation.
        NotifyItemActivated(mod_index, tab_index, section_index, item_index, mod_id.c_str(), tab_key.c_str(), item_key.c_str());
        if (ctrlType == CRIMSON_CONTROL_KEYBIND || ctrlType == CRIMSON_CONTROL_GAMEPAD_BIND) {
            TriggerItemHotkey(mod_id, tab_key, item_key);
        }
    }
    // 触发按钮：先 Mod 自身的 on_button_clicked，再注册中心登记的回调
    // Fire button: the mod's own on_button_clicked first, then the registry-registered handler
    if (trigger_button) {
        if (btn_fn) InvokeRegistered(callbackGate, mod_id, "on_button_clicked", SafeInvokeButtonClicked, btn_fn, tab_key.c_str(), item_key.c_str(), user_data);
        if (btn_handler.fn) InvokeRegistered(callbackGate, mod_id, "item.on_button", SafeInvokeButtonHandler, btn_handler.fn, mod_id.c_str(), item_key.c_str(), btn_handler.user_data);
    }
    if (value_changed && changed_fn) {
        CrimsonSettingValue c_val = updated.ToC();
        InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    // 纯按钮控件没有值变化，也要以 NONE 类型通知一次 on_setting_changed
    // A pure button control has no value change, but still notifies on_setting_changed once with a NONE-typed value
    } else if (ctrlType == CRIMSON_CONTROL_BUTTON && changed_fn) {
        CrimsonSettingValue c_val{};
        c_val.type = CRIMSON_VALUE_NONE;
        InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

// 设置文本类条目的值（统一经 ValidValue 校验，超长或非法内容直接拒绝），然后在锁外回调 Mod
// Set a text item's value (validated uniformly via ValidValue; overlong or invalid content is rejected), then notify the mod outside the lock
bool ModRegistry::SetItemTextValue(std::size_t mod_index,
                                  std::size_t tab_index,
                                  std::size_t section_index,
                                  std::size_t item_index,
                                  const std::string& new_text,
                                  const char* expected_mod, const char* expected_tab, const char* expected_item, bool embedded) {
    std::string mod_id;
    std::string tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        mod_id = mod.mod_id;
        if (expected_mod && mod_id != expected_mod) return false;
        if (tab_index >= mod.tabs.size()) return false;
        auto& tab = mod.tabs[tab_index];
        tab_key = tab.key;
        if (expected_tab && tab_key != expected_tab) return false;
        if (section_index >= tab.sections.size()) return false;
        auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;
        // 隐藏仅影响标准列表。嵌入控件仍校验页面所有者、分区、稳定键及只读状态。
        // Hidden rows stay out of the list. Embedded controls still require owner, section, key and write access.
        const bool onCanvas = embedded && mod.enabled && m_custom_page.UsesCustomCanvas() && m_custom_page.mod_id == mod_id;
        if (expected_item && (sec.hidden || (sec.items[item_index].hidden && !onCanvas) ||
                              sec.items[item_index].key != expected_item)) return false;

        auto& item = sec.items[item_index];
        if (item.read_only) return false;
        // 只接受以字符串保存的控件；开关、滑块等非文本项不得被改写为字符串。
        // Accept only string-valued controls; toggles, sliders and other non-text items must never be rewritten as strings.
        switch (item.control_type) {
            case CRIMSON_CONTROL_TEXT: case CRIMSON_CONTROL_MULTILINE_TEXT: case CRIMSON_CONTROL_DATE:
            case CRIMSON_CONTROL_TIME: case CRIMSON_CONTROL_KEYBIND: case CRIMSON_CONTROL_GAMEPAD_BIND:
            case CRIMSON_CONTROL_RANGE_SLIDER: case CRIMSON_CONTROL_FILE_PATH: case CRIMSON_CONTROL_FONT:
                break;
            default:
                return false;
        }
        // 提交前统一构造候选值并走 ValidValue：单行控件禁止写入换行，超长按 UTF-8 码点拒绝而不是按字节静默截断。
        // Build a candidate value and validate it uniformly via ValidValue before committing: single-line controls cannot receive line breaks, and overlong input is rejected by UTF-8 code point count instead of being silently byte-truncated.
        OwnedSettingValue candidate{};
        candidate.type = CRIMSON_VALUE_STRING;
        candidate.str_val = new_text;
        if (!ValidValue(item, candidate)) return false;
        // 绑定类控件要校验键盘/手柄兼容性
        // Binding controls validate keyboard/gamepad compatibility
        if (!AllowedBinding(mod,tab.key,item,new_text)) return false;
        RememberRestartBaseline(mod, tab_key, item);
        item.current_value = std::move(candidate);
        mod.MarkEdited(tab_key);
        ++m_revision;
        updated = item.current_value;
        item_key = item.key;
        fn = mod.on_setting_changed;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        callbackGate = mod.callbacksGate;
    }
    if (fn) {
        CrimsonSettingValue c_val = updated.ToC();
        InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

// 恢复默认值：优先调用 Mod 的 reset_defaults；没有该回调时逐条回退并走 on_setting_changed 兜底
// Reset to defaults: prefer the mod's reset_defaults; without it, fall back per item and notify via on_setting_changed
bool ModRegistry::ResetToDefaults(std::size_t mod_index, int tab_index, const char* expected_mod, const char* expected_tab) {
    std::string mod_id;
    CrimsonModResetDefaultsFn reset_fn = nullptr;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    std::string tab_key;
    bool has_tab_key = false;

    struct PendingChange {
        std::string tab_key;
        std::string key;
        OwnedSettingValue val;
    };
    std::vector<PendingChange> fallback_changes;
    std::vector<std::string> reset_tabs;
    bool split_reset = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        mod_id = mod.mod_id;
        if (expected_mod && mod_id != expected_mod) return false;

        reset_fn = mod.reset_defaults;
        changed_fn = mod.on_setting_changed;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        callbackGate = mod.callbacksGate;

        // tab_index >= 0 时只重置指定页签；主页页签没有可重置的设置项
        // When tab_index >= 0 only that tab is reset; the homepage tab has no resettable settings
        if (tab_index >= 0) {
            if (static_cast<std::size_t>(tab_index) >= mod.tabs.size()) return false;
            if (mod.tabs[tab_index].is_homepage) return false;
            tab_key = mod.tabs[tab_index].key;
            if (expected_tab && tab_key != expected_tab) return false;
            if (mod.managed_tabs.contains(tab_key)) return false;
            has_tab_key = true;
        }

        split_reset = tab_index < 0 && !mod.managed_tabs.empty();

        for (std::size_t t = 0; t < mod.tabs.size(); ++t) {
            if (tab_index >= 0 && static_cast<int>(t) != tab_index) continue;
            if (mod.tabs[t].is_homepage) continue;
            if (mod.managed_tabs.contains(mod.tabs[t].key)) continue;
            reset_tabs.push_back(mod.tabs[t].key);
            // 模组自行重置的未加载页签：保存时清除其存储值，加载时不再套用。
            // Unloaded tabs reset by the mod itself: drop their stored values on save and skip them on load.
            if (reset_fn && !mod.tabs[t].content_loaded) mod.persist_reset_tabs.insert(mod.tabs[t].key);
            for (auto& sec : mod.tabs[t].sections) {
                for (auto& item : sec.items) {
                    // 跳过只读/按钮/空行/长文本/自绘行/无默认值的条目
                    // Skip read-only, button, empty-row, long-text, custom-row or default-less items
                    if (item.read_only ||
                        item.control_type == CRIMSON_CONTROL_BUTTON ||
                        item.control_type == CRIMSON_CONTROL_EMPTY_ROW ||
                        item.control_type == CRIMSON_CONTROL_LONG_TEXT ||
                        item.control_type == CRIMSON_CONTROL_CUSTOM_ROW ||
                        item.default_value.type == CRIMSON_VALUE_NONE) {
                        continue;
                    }
                    // 当前值回退为默认值
                    // Restore the current value from the default value
                    RememberRestartBaseline(mod, mod.tabs[t].key, item);
                    item.current_value = item.default_value;
                    mod.MarkEdited(mod.tabs[t].key);
                    ++m_revision;
                    // 没有 reset_defaults 时先记录兜底变更，稍后逐条通知
                    // Without reset_defaults, record fallback changes here to notify them one by one later
                    if (!reset_fn) {
                        fallback_changes.push_back({ mod.tabs[t].key, item.key, item.current_value });
                    }
                }
            }
        }
        if (reset_tabs.empty()) return false;
        if (reset_fn) {
            mod.has_unsaved_changes = true;
            ++m_revision;
        }
    }

    // 优先让 Mod 自己重置；否则用收集到的兜底变更逐条走 on_setting_changed
    // Prefer the mod's own reset_defaults; otherwise replay fallback changes via on_setting_changed
    if (reset_fn) {
        if (split_reset) {
            for (const auto& key : reset_tabs)
                InvokeRegistered(callbackGate, mod_id, "reset_defaults", SafeInvokeResetDefaults, reset_fn, key.c_str(), user_data);
        } else InvokeRegistered(callbackGate, mod_id, "reset_defaults", SafeInvokeResetDefaults, reset_fn, has_tab_key ? tab_key.c_str() : nullptr, user_data);
    } else if (changed_fn) {
        for (const auto& ch : fallback_changes) {
            CrimsonSettingValue c_val = ch.val.ToC();
            InvokeRegistered(callbackGate, mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, ch.tab_key.c_str(), ch.key.c_str(), &c_val, user_data);
        }
    }
    return true;
}

// 在注册表锁外获取翻译。工作线程与同步保存共用对话框队列，菜单关闭后仍可提示。
// Localize outside the registry lock. The worker and synchronous mod saves share
// the same dialog queue, even when the menu has already closed.
static std::shared_ptr<DialogRequest> MakeRestartNotice(const std::string& mod_id) {
    auto notice = std::make_shared<DialogRequest>();
    notice->mod_id = mod_id;
    notice->restart_notice = true;
    notice->title = I18nManager::Instance().GetText("cmm_restart_title", "Restart Required");
    notice->message = I18nManager::Instance().GetText("cmm_restart_saved",
        "Settings saved. Some changes will take effect after restarting the game.");
    notice->yes_text = I18nManager::Instance().GetText("cmm_key_close", "Close");
    return notice;
}

void ModRegistry::QueueRestartNoticeLocked(const RegisteredMod& mod, std::shared_ptr<DialogRequest> notice) {
    const auto& name = mod.mod_name.empty() ? mod.fallback_name : mod.mod_name;
    notice->message = (name.empty() ? mod.mod_id : name) + " " + notice->message;
    // 容量与去重检查统一走入队函数，重启通知不再绕过限制。
    // Capacity and dedup checks go through the unified enqueue, so restart notices no longer bypass the limits.
    EnqueueDialogLocked(std::move(notice));
}

static void ShowRestartToast(const std::string& mod_id, const std::string& display_name) {
    const std::string title = I18nManager::Instance().GetText("cmm_restart_title", "Restart Required");
    const std::string body = (display_name.empty() ? mod_id : display_name) + " " +
        I18nManager::Instance().GetText("cmm_restart_saved",
            "Settings saved. Some changes will take effect after restarting the game.");
    CrimsonToast toast{};
    toast.struct_size = sizeof(toast);
    toast.style = CRIMSON_TOAST_EVENT;
    toast.title = title.c_str();
    toast.message = body.c_str();
    toast.duration_ms = 3000;
    toast.fade_in_ms = 250;
    toast.fade_out_ms = 500;
    ModRegistry::Instance().ShowToast(mod_id, &toast);
}

// 保存 Mod：导出已加载普通页签的可保存条目，模组负责合并完整配置。
// Save the mod: export eligible values from loaded ordinary tabs; the mod merges its complete configuration.
bool ModRegistry::SaveMod(std::size_t mod_index, const char* expected_mod, bool auto_save) {
    std::string mod_id;
    CrimsonModSaveConfigFn save_cfg_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;

    struct OwnedEntry {
        std::string       tab_key;
        std::string       item_key;
        OwnedSettingValue val;
        std::uint64_t restart_revision = 0;
    };
    std::vector<OwnedEntry> snapshot;
    bool requires_restart = false;
    bool persist = false;
    std::vector<std::string> cleared_tabs;
    std::unordered_set<std::string> saving_tabs;
    std::uint64_t registration_id = 0;
    std::shared_ptr<ModSaveGate> save_gate;

    // 先按稳定身份取到本代次的保存门控并持有，同模组保存完全序列化，避免旧快照后写盘覆盖新值。
    // Resolve this generation's save gate by stable identity and hold it first, fully serializing same-mod saves so an old snapshot cannot overwrite newer values on disk.
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        const auto& mod = m_mods[mod_index];
        if (expected_mod && mod.mod_id != expected_mod) return false;
        registration_id = mod.registration_id;
        save_gate = mod.save_gate;
    }
    if (!save_gate) return false;
    std::unique_lock gate_lock(save_gate->serialize);
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size() || m_mods[mod_index].registration_id != registration_id) return false;
    }

    // 只重建已失效且有编辑的页签。回调可修改注册表，因此释放锁后调用，再按键重新定位。
    // Rebuild only invalidated tabs with edits. Invoke callbacks outside the registry lock and resolve again by key.
    std::vector<std::string> reload;
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        const auto& mod = m_mods[mod_index];
        if (expected_mod && mod.mod_id != expected_mod) return false;
        if (mod.registration_id != registration_id) return false;
        for (const auto& tab : mod.tabs) {
            if (!tab.content_loaded && mod.edited_tabs.contains(tab.key) &&
                !mod.managed_tabs.contains(tab.key) && !mod.persist_reset_tabs.contains(tab.key))
                reload.push_back(tab.key);
        }
    }
    for (const auto& key : reload) {
        std::size_t index = 0;
        std::string language;
        {
            std::lock_guard lock(m_mutex);
            if (mod_index >= m_mods.size() || m_mods[mod_index].registration_id != registration_id) return false;
            const auto& mod = m_mods[mod_index];
            while (index < mod.tabs.size() && mod.tabs[index].key != key) ++index;
            if (index == mod.tabs.size()) return false;
            language = mod.tabs_lang_code;
        }
        EnsureTabContentLoaded(mod_index, index, language);
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        if (mod.registration_id != registration_id) return false;
        // 回调失败、页签丢失或再次失效时保留未保存的编辑。
        // Keep edits pending if the callback failed or a tab is missing or invalidated again.
        for (const auto& key : mod.edited_tabs) {
            if (mod.managed_tabs.contains(key) || mod.persist_reset_tabs.contains(key)) continue;
            if (std::none_of(mod.tabs.begin(), mod.tabs.end(), [&](const RegisteredTab& tab) {
                    return tab.key == key && tab.content_loaded && !tab.is_homepage;
                })) return false;
        }
        mod_id = mod.mod_id;
        save_cfg_fn = mod.on_save_config;
        if (expected_mod && mod_id != expected_mod) return false;
        // 启用宿主托管保存时 on_save_config 可以为空。
        // With host-managed saving, on_save_config may be null.
        persist = ModPersistenceStore::Instance().IsEnabled(mod_id);
        if (!save_cfg_fn && !persist) return false;
        cleared_tabs.assign(mod.persist_reset_tabs.begin(), mod.persist_reset_tabs.end());
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        callbackGate = mod.callbacksGate;
        // 先清除已有修改标记，保留回调中产生的新修改；失败时恢复标记。
        // Clear previous edits while preserving edits made inside the callback; restore the flag on failure.
        saving_tabs.swap(mod.edited_tabs);
        mod.has_unsaved_changes = false;
        ++m_revision;

        // 收集需要导出的配置条目快照（跳过主页/未加载页签）
        // Snapshot the config entries to export (skip homepage/unloaded tabs)
        if (save_cfg_fn || persist) {
            for (const auto& tab : mod.tabs) {
                if (tab.is_homepage || !tab.content_loaded || mod.managed_tabs.contains(tab.key)) continue;
                for (const auto& sec : tab.sections) {
                    for (const auto& item : sec.items) {
                        // 跳过只读/按钮/空行/长文本/自绘行，不参与保存
                        // Skip read-only, button, empty-row, long-text and custom-row items; they are not saved
                        if (item.read_only ||
                            item.control_type == CRIMSON_CONTROL_BUTTON ||
                            item.control_type == CRIMSON_CONTROL_EMPTY_ROW ||
                            item.control_type == CRIMSON_CONTROL_LONG_TEXT ||
                            item.control_type == CRIMSON_CONTROL_CUSTOM_ROW) {
                            continue;
                        }
                        const auto baseline = mod.restart_baselines.find(tab.key + "\n" + item.key);
                        snapshot.push_back({ tab.key, item.key, item.current_value,
                            baseline != mod.restart_baselines.end() ? baseline->second.revision : 0 });
                        if (item.requires_restart && baseline != mod.restart_baselines.end() &&
                            !SameSettingValue(baseline->second.baseline, item.current_value)) requires_restart = true;
                    }
                }
            }
        }
    }

    // 批量导出：把快照转换成 C 结构数组交给 Mod 持久化
    // Bulk export: convert the snapshot to a C array and hand it to the mod for persistence
    std::vector<CrimsonModConfigEntry> c_entries;
    c_entries.reserve(snapshot.size());
    for (const auto& e : snapshot) {
        c_entries.push_back({ e.tab_key.c_str(), e.item_key.c_str(), e.val.ToC() });
    }
    // 宿主先合并写入自己的文件，再照常调用模组的保存回调；任一失败都保留未保存状态。
    // The host merges into its own file first, then calls the mod's save callback as usual; either failure keeps the unsaved state.
    bool persisted = false;
    if (persist) {
        std::vector<StoredEntry> stored;
        stored.reserve(snapshot.size());
        for (const auto& e : snapshot) stored.push_back({ e.tab_key, e.item_key, e.val });
        persisted = ModPersistenceStore::Instance().Save(mod_id, stored, cleared_tabs);
    }
    bool completed = !persist || persisted;
    if (completed && save_cfg_fn) {
        completed = InvokeRegistered(callbackGate, mod_id, "on_save_config", SafeInvokeSaveConfig, save_cfg_fn,
            c_entries.empty() ? nullptr : c_entries.data(), static_cast<std::uint32_t>(c_entries.size()), user_data);
    }
    auto notice = completed && requires_restart && !auto_save ? MakeRestartNotice(mod_id) : nullptr;
    std::string restartToastName;
    bool showRestartToast = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& mod : m_mods) if (mod.registration_id == registration_id) {
            if (persisted) for (const auto& tab : cleared_tabs) mod.persist_reset_tabs.erase(tab);
            if (!completed) {
                mod.edited_tabs.merge(saving_tabs);
                mod.has_unsaved_changes = true;
            } else {
                // 只确认已交给保存回调的快照；回调中再次编辑的值留待下次保存比较。
                // Acknowledge only the saved snapshot; values edited inside the callback remain comparable on the next save.
                for (const auto& entry : snapshot) {
                    const auto baseline = mod.restart_baselines.find(entry.tab_key + "\n" + entry.item_key);
                    if (baseline == mod.restart_baselines.end()) continue;
                    if (baseline->second.revision == entry.restart_revision) mod.restart_baselines.erase(baseline);
                    else baseline->second.baseline = entry.val;
                }
                if (notice) QueueRestartNoticeLocked(mod, std::move(notice));
                else if (requires_restart && auto_save) {
                    showRestartToast = true;
                    restartToastName = mod.mod_name.empty() ? mod.fallback_name : mod.mod_name;
                }
            }
            ++m_revision;
            break;
        }
    }
    if (showRestartToast) ShowRestartToast(mod_id, restartToastName);
    return completed;
}

// 独立 SEH 叶函数把失败传回宿主，避免清除仍未恢复的工作状态。
// A separate SEH leaf returns failures to the host so unrestored working state stays pending.
static int SafeInvokeDiscard(CrimsonModDiscardChangesFn callback, const char* const* tabs, uint32_t count, void* user) {
    __try { return callback(tabs, count, user) == 1 ? 1 : 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { LogError("Mod discard callback raised an exception"); return 0; }
}

bool ModRegistry::SetDiscardCallback(const std::string& mod_id, CrimsonModDiscardChangesFn callback, void* user_data) {
    if (!SafeModId(mod_id)) return false;
    std::shared_ptr<DiscardHandler> next, previous;
    if (callback) {
        next = std::make_shared<DiscardHandler>();
        next->callback = callback;
        next->user_data = user_data;
        next->module = RetainCallbackModule(callback);
        if (!next->module) return false;
    }
    const auto gate = FindSaveGate(mod_id);
    if (!gate) return false;
    std::lock_guard serial(gate->serialize);
    std::lock_guard lock(m_mutex);
    for (auto& mod : m_mods) if (mod.mod_id == mod_id && mod.save_gate == gate) {
        previous = std::exchange(mod.discard_handler, std::move(next));
        return true;
    }
    return false;
}

// 在普通页签失效前通知模组恢复已保存状态；失败保持页面与待保存标记。
// Notify the mod to restore saved state before invalidating ordinary tabs; failure retains content and pending edits.
bool ModRegistry::DiscardModChanges(std::size_t mod_index, const char* expected_mod) {
    std::shared_ptr<DiscardHandler> handler;
    std::shared_ptr<ModSaveGate> gate;
    std::shared_ptr<CallbackGate> callbackGate;
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        gate = m_mods[mod_index].save_gate;
    }
    std::lock_guard serial(gate->serialize);
    std::string mod_id;
    std::vector<std::string> tabs;
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        if (mod.save_gate != gate) return false;
        callbackGate = mod.callbacksGate;
        if ((expected_mod && mod.mod_id != expected_mod) || mod.discarding) return false;
        mod_id = mod.mod_id;
        const bool menu_failed = mod_id == kHostModId && HostConfigStore::Instance().MenuSaveFailed();
        if (mod.has_unsaved_changes || menu_failed) handler = mod.discard_handler;
        for (const auto& tab : mod.tabs)
            if (!tab.is_homepage && !mod.managed_tabs.contains(tab.key)) tabs.push_back(tab.key);
    }
    std::vector<const char*> keys;
    keys.reserve(tabs.size());
    for (const auto& tab : tabs) keys.push_back(tab.c_str());
    {
        std::lock_guard lock(m_mutex);
        if (mod_index >= m_mods.size() || m_mods[mod_index].save_gate != gate) return false;
        m_mods[mod_index].discarding = true;
    }
    bool restored = !handler;
    if (handler) {
        try {
            restored = InvokeRegistered(callbackGate, mod_id, "on_discard_changes", SafeInvokeDiscard,
                handler->callback, keys.data(), static_cast<uint32_t>(keys.size()), handler->user_data) == 1;
        } catch (...) {
            // 派发器自身失败也必须走统一收尾，解除正在放弃的标记并保留修改。
            // Dispatcher failures also use common cleanup to clear the discarding flag and retain edits.
            LogError("Mod discard callback dispatch failed: mod=%s", mod_id.c_str());
        }
    }
    std::lock_guard lock(m_mutex);
    for (auto& mod : m_mods) if (mod.save_gate == gate && mod.discarding) {
        mod.discarding = false;
        if (!restored) return false;
        mod.has_unsaved_changes = false;
        mod.edited_tabs.clear();
        mod.restart_baselines.clear();
        mod.persist_applied_tabs.clear();
        mod.persist_reset_tabs.clear();
        for (auto& tab : mod.tabs) {
            if (!tab.is_homepage && !mod.managed_tabs.contains(tab.key)) {
                mod.load_revision = ++m_nextLoadRevision;
                tab.content_loaded = false;
                tab.sections.clear();
            }
        }
        ++m_revision;
        return true;
    }
    return false;
}

// 查询指定 Mod 当前是否有未保存的修改
// Query whether the given mod has unsaved changes
bool ModRegistry::HasUnsavedChanges(std::size_t mod_index) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    const auto& mod = m_mods[mod_index];
    return mod.has_unsaved_changes || (mod.mod_id == kHostModId && HostConfigStore::Instance().MenuSaveFailed());
}

// 使指定 Mod 的页签列表失效，下次访问时重新向 Mod 拉取
// Invalidate the mod's tab list so it is re-fetched from the mod next time
bool ModRegistry::UpdateTabs(const std::string& mod_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id == mod_id) {
            mod.load_revision = ++m_nextLoadRevision;
            mod.tabs_loaded = false;
            ++m_revision;
            return true;
        }
    }
    return false;
}

// 直接更新或清空某页签内容（new_content 为空表示使缓存失效）
// Directly update or invalidate a tab's content (null new_content means invalidate the cache)
bool ModRegistry::UpdateTabContent(const std::string& mod_id, const std::string& tab_key, const CrimsonModTabContent* new_content) {
    std::vector<RegisteredSection> parsed;
    // 先在锁外解析校验新内容，非法则拒绝
    // Parse and validate the new content outside the lock first; reject when invalid
    if (new_content && !ParseSections(*new_content, parsed)) {
        return false;
    }
    const auto stored = new_content ? ReadStoredTab(mod_id, tab_key) : nullptr;
    std::vector<StoredChange> changes;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    std::unique_lock<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (tab.key == tab_key) {
                mod.load_revision = ++m_nextLoadRevision;
                if (new_content) {
                    for (auto& section : parsed)
                        for (auto& item : section.items) ApplyTableCellStyles(mod, tab_key, item);
                    // 页签首次经此路径获得内容时同样套用存储值。
                    // Stored values also apply when a tab first receives content through this path.
                    ApplyStoredValues(mod, tab_key, parsed, stored.get(), changes);
                    changed_fn = mod.on_setting_changed;
                    user_data = mod.user_data;
                    callbackModule = mod.callbackModule;
                    callbackGate = mod.callbacksGate;
                    auto language = I18nManager::Instance().GetActiveLanguage();
                    // 已加载且内容与语言均未变化时不提升修订号。
                    // Keep the revision when the loaded content and language are unchanged.
                    if (tab.content_loaded && tab.loaded_lang_code == language && tab.sections == parsed && changes.empty()) return true;
                    tab.sections = std::move(parsed);
                    tab.content_loaded = true;
                    tab.loaded_lang_code = std::move(language);
                } else {
                    tab.content_loaded = false;
                    tab.sections.clear();
                }
                ++m_revision;
                lock.unlock();
                NotifyStoredChanges(callbackGate, mod_id, changed_fn, user_data, changes);
                return true;
            }
        }
        // 若页签尚未加载但传入了 new_content，仅标记页签待按需加载（不强制提前载入非当前页）
        // If the tab is not loaded yet but new_content is provided, just mark it for lazy loading (do not force-load non-current tabs)
        return true;
    }
    return false;
}


// 设置分区可见性（内部以 hidden 取反存储）
// Set section visibility (stored internally as the inverted hidden flag)
bool ModRegistry::SetSectionVisible(const std::string& mod_id, const std::string& tab_key, const std::string& section_key, bool visible) {
    std::lock_guard<std::mutex> lock(m_mutex);
    bool updated = false;
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (!tab_key.empty() && tab.key != tab_key) continue;
            for (auto& sec : tab.sections) {
                if (sec.key == section_key) {
                    sec.hidden = !visible;
                    updated = true;
                }
            }
        }
    }
    if (updated) ++m_revision;
    return updated;
}


// 通知 Mod 指针进入了某个自绘行
// Notify the mod that the pointer entered a custom row
void ModRegistry::NotifyCustomRowEnter(const std::string& mod_id, const std::string& tab_key, const std::string& item_key) {
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    CrimsonModCustomRowEnterFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_enter; ud = m.user_data; callbackModule = m.callbackModule; callbackGate = m.callbacksGate; break; }
        }
    }
    if (fn) InvokeRegistered(callbackGate, mod_id, "on_custom_row_enter", SafeInvokeCustomRowEnter, fn, tab_key.c_str(), item_key.c_str(), ud);
}

// 通知 Mod 指针离开了某个自绘行
// Notify the mod that the pointer left a custom row
void ModRegistry::NotifyCustomRowExit(const std::string& mod_id, const std::string& tab_key, const std::string& item_key) {
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    CrimsonModCustomRowExitFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_exit; ud = m.user_data; callbackModule = m.callbackModule; callbackGate = m.callbacksGate; break; }
        }
    }
    if (fn) InvokeRegistered(callbackGate, mod_id, "on_custom_row_exit", SafeInvokeCustomRowExit, fn, tab_key.c_str(), item_key.c_str(), ud);
}

// 请求 Mod 绘制某个自绘行
// Ask the mod to render a custom row
void ModRegistry::RenderCustomRow(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomRenderContext& ctx, void* drawingTarget) {
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    CrimsonModCustomRowRenderFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_render; ud = m.user_data; callbackModule = m.callbackModule; callbackGate = m.callbacksGate; break; }
        }
    }
    cmm::api::DrawScope drawScope(drawingTarget ? drawingTarget : ctx.d2d1_render_target);
    if (fn) InvokeRegistered(callbackGate, mod_id, "on_custom_row_render", SafeInvokeCustomRowRender, fn, tab_key.c_str(), item_key.c_str(), &ctx, ud);
}

// 把输入事件分发给自绘行，返回事件是否被消费
// Dispatch an input event to the custom row; returns whether the event was consumed
bool ModRegistry::DispatchCustomRowInput(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomInputEvent& ev) {
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<CallbackGate> callbackGate;
    CrimsonModCustomRowInputFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_input; ud = m.user_data; callbackModule = m.callbackModule; callbackGate = m.callbacksGate; break; }
        }
    }
    return fn ? (InvokeRegistered(callbackGate, mod_id, "on_custom_row_input", SafeInvokeCustomRowInput, fn, tab_key.c_str(), item_key.c_str(), &ev, ud) != 0) : false;
}

// 打开第三层自定义页面；若已有页面处于激活状态，先触发其 on_exit
// Open a third-level custom page; if another page is active, fire its on_exit first
bool ModRegistry::OpenCustomPage(const std::string& mod_id, const std::string& page_id, const CrimsonModCustomPageCallbacks* callbacks,
                                 void* user_data, std::uint32_t flags, std::shared_ptr<void> callback_data) {
    constexpr auto previewFlags = CRIMSON_PAGE_GAME_CONTROLS | CRIMSON_PAGE_RETURN_TO_GAME;
    if ((flags & previewFlags) && !(flags & CRIMSON_PAGE_PREVIEW)) return false;
    constexpr std::uint32_t kCanvasPageFlagMask = CRIMSON_PAGE_TRANSPARENT | CRIMSON_PAGE_NO_TABBAR |
        CRIMSON_PAGE_FULLSCREEN | CRIMSON_PAGE_PREVIEW | previewFlags;
    if (flags & CRIMSON_PAGE_PREVIEW) flags |= CRIMSON_PAGE_TRANSPARENT | CRIMSON_PAGE_FULLSCREEN;
    const bool hostControls = (flags == CRIMSON_PAGE_HOST_CONTROLS);
    if (mod_id.empty() || page_id.empty() || !callbacks ||
        (!hostControls && (flags & ~kCanvasPageFlagMask) != 0u)) return false;
    if (hostControls && (callbacks->on_render || callbacks->on_input || callbacks->on_enter || callbacks->on_exit)) return false;
    ActiveCustomPage prev;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::shared_ptr<CallbackGate> gate;
        for (const auto& m : m_mods) {
            // 被玩家禁用的模组不能打开自定义页面。
            // A mod disabled by the player cannot open custom pages.
            if (m.mod_id == mod_id && m.enabled) { gate = m.callbacksGate; break; }
        }
        if (!gate) return false;
        prev = m_custom_page;
        // 页面打开那一刻菜单是否开着决定返回去向：开着说明用户从列表进入，返回时回到列表；
        // 关着说明 mod 自行弹出页面，返回时直接回游戏。切换页面时继承前一页的去向。
        // Whether the menu is open at page-open time decides the back destination: open means the user
        // navigated from the list (back returns to the list); closed means the mod raised the page itself
        // (back returns straight to the game). Switching pages inherits the previous page's destination.
        const bool returnToGame = (flags & CRIMSON_PAGE_RETURN_TO_GAME) ||
            (prev.active ? prev.return_to_game : !Overlay::Instance().IsOpen());
        if (prev.entered && m_custom_page_thread != GetCurrentThreadId()) {
            m_pending_page_exits.push_back(prev);
            prev = {};
        }
        m_custom_page.texture.reset();
        m_custom_page.excludeCapture = false;
        m_custom_page.active = true;
        m_custom_page.flags = flags;
        m_gameControls = (flags & CRIMSON_PAGE_GAME_CONTROLS) != 0;
        m_custom_page.mod_id = mod_id;
        m_custom_page.page_id = page_id;
        m_custom_page.callbacks = *callbacks;
        m_custom_page.callbacksGate = gate;
        m_custom_page.callbackModule = RetainCallbackModule(callbacks->on_render);
        m_custom_page.user_data = user_data;
        m_custom_page.callbackData = std::move(callback_data);
        m_custom_page.entered = false;
        m_custom_page.return_to_game = returnToGame;
        ++m_revision;
    }
    // 旧页面已进入过，切换前先回调它的 on_exit
    // The previous page was entered, so fire its on_exit before switching
    if (prev.active && prev.entered && prev.callbacks.on_exit) {
        InvokeRegistered(prev.callbacksGate, prev.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    Overlay::Instance().RequestOpen();
    return true;
}

// 关闭当前自定义页面（mod_id 非空时校验归属），并在锁外回调 on_exit
// Close the active custom page (validating ownership when mod_id is non-empty) and fire on_exit outside the lock
bool ModRegistry::CloseCustomPage(const std::string& mod_id) {
    ActiveCustomPage prev;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_custom_page.active) return false;
        if (!mod_id.empty() && m_custom_page.mod_id != mod_id) return false;
        prev = m_custom_page;
        if (prev.return_to_game && (prev.flags & CRIMSON_PAGE_PREVIEW))
            Overlay::Instance().RequestPreviewClose();
        if (prev.entered && m_custom_page_thread != GetCurrentThreadId()) {
            m_pending_page_exits.push_back(prev);
            prev = {};
        }
        m_gameControls = false;
        m_custom_page = {};
        ++m_revision;
    }
    if (prev.entered && prev.callbacks.on_exit) {
        InvokeRegistered(prev.callbacksGate, prev.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    return true;
}

// 获取当前激活的自定义页面副本
// Get a copy of the currently active custom page
ActiveCustomPage ModRegistry::GetActiveCustomPage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_custom_page;
}

void ModRegistry::FlushCustomPageExits() {
    // 后台请求只改变页面状态；退出与进入回调在渲染线程依次执行。
    // Background requests only change page state; exit and enter callbacks run sequentially on the render thread.
    std::vector<ActiveCustomPage> exits;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_custom_page_thread = GetCurrentThreadId();
        exits.swap(m_pending_page_exits);
    }
    for (const auto& page : exits) {
        if (page.callbacks.on_exit) InvokeRegistered(page.callbacksGate, page.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, page.callbacks.on_exit, page.page_id.c_str(), page.user_data);
    }
}

// 首次进入前先派发上一页的退出，避免后台切页时交错回调。
// Deliver exits before entering the next page, including switches requested by a worker.
void ModRegistry::EnsureCustomPageEntered() {
    FlushCustomPageExits();
    ActiveCustomPage cp;
    bool need_enter = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_custom_page.active && !m_custom_page.entered) {
            m_custom_page.entered = true;
            cp = m_custom_page;
            need_enter = true;
        }
    }
    // 在锁外调用 on_enter
    // Invoke on_enter outside the lock
    if (need_enter && cp.callbacks.on_enter) {
        InvokeRegistered(cp.callbacksGate, cp.mod_id, "custom_page.on_enter", SafeInvokeCustomPageEnter, cp.callbacks.on_enter, cp.page_id.c_str(), cp.user_data);
    }
}

// 渲染当前自定义页面（先确保已进入）
// Render the active custom page (ensuring it has been entered first)
void ModRegistry::RenderCustomPage(const CrimsonCustomRenderContext& ctx, void* drawingTarget) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (cp.active && cp.callbacks.on_render) {
        cmm::api::DrawScope drawScope(drawingTarget ? drawingTarget : ctx.d2d1_render_target);
        InvokeRegistered(cp.callbacksGate, cp.mod_id, "custom_page.on_render", SafeInvokeCustomPageRender, cp.callbacks.on_render, cp.page_id.c_str(), &ctx, cp.user_data);
    }
}

// 把输入事件分发给当前自定义页面，返回事件是否被消费
// Dispatch an input event to the active custom page; returns whether it was consumed
// 每次真实按下仅在所属页面回调期间允许转交一次。
    // Allow a single forward only during the owning page's physical mouse-down callback.
static thread_local const std::string* previewClickOwner = nullptr;
bool ModRegistry::ConsumePreviewClick(const char* mod) {
    if (!mod || !previewClickOwner || *previewClickOwner != mod) return false;
    previewClickOwner = nullptr;
    return true;
}

bool ModRegistry::DispatchCustomPageInput(const CrimsonCustomInputEvent& ev) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (!cp.active || !cp.callbacks.on_input) return false;
    struct RestoreOwner {
        const std::string* saved;
        ~RestoreOwner() { previewClickOwner = saved; }
    } restore{previewClickOwner};
    previewClickOwner = (cp.flags & CRIMSON_PAGE_PREVIEW) && ev.kind == CRIMSON_INPUT_MOUSE_DOWN &&
        ev.mouse_button == 1 ? &cp.mod_id : nullptr;
    return InvokeRegistered(cp.callbacksGate, cp.mod_id, "custom_page.on_input", SafeInvokeCustomPageInput, cp.callbacks.on_input, cp.page_id.c_str(), &ev, cp.user_data) != 0;
}

bool ModRegistry::SetTabCustomPage(const std::string& mod_id, const std::string& tab_key,
                                   const CrimsonCustomPageOptions* options, std::shared_ptr<void> callback_data) {
    if (mod_id.empty() || tab_key.empty()) return false;
    constexpr std::uint32_t kCanvasPageFlagMask = CRIMSON_PAGE_TRANSPARENT | CRIMSON_PAGE_NO_TABBAR | CRIMSON_PAGE_FULLSCREEN;
    if (options) {
        if (options->struct_size != sizeof(*options)) return false;
        if ((options->flags & ~kCanvasPageFlagMask) != 0u) return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto mod = std::find_if(m_mods.begin(), m_mods.end(), [&](const RegisteredMod& m) { return m.mod_id == mod_id; });
    if (mod == m_mods.end()) return false;
    if (!options) {
        auto it = m_tab_custom_pages.find(mod_id);
        if (it != m_tab_custom_pages.end()) {
            it->second.erase(tab_key);
            if (it->second.empty()) m_tab_custom_pages.erase(it);
        }
        ++m_revision;
        return true;
    }
    RegisteredCustomPageBinding binding;
    binding.flags = options->flags;
    binding.page_id = tab_key;
    binding.callbacks = options->callbacks;
    binding.user_data = options->user_data;
    binding.modId = mod_id;
    binding.callbacksGate = mod->callbacksGate;
    binding.callbackModule = RetainCallbackModule(options->callbacks.on_render);
    binding.callbackData = std::move(callback_data);
    m_tab_custom_pages[mod_id][tab_key] = std::move(binding);
    ++m_revision;
    return true;
}

bool ModRegistry::SetModCustomPage(const std::string& mod_id, const std::string& page_id,
                                   const CrimsonCustomPageOptions* options, std::shared_ptr<void> callback_data) {
    if (mod_id.empty()) return false;
    constexpr std::uint32_t kCanvasPageFlagMask = CRIMSON_PAGE_TRANSPARENT | CRIMSON_PAGE_NO_TABBAR | CRIMSON_PAGE_FULLSCREEN;
    if (options) {
        if (page_id.empty() || options->struct_size != sizeof(*options)) return false;
        if ((options->flags & ~kCanvasPageFlagMask) != 0u) return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto mod = std::find_if(m_mods.begin(), m_mods.end(), [&](const RegisteredMod& m) { return m.mod_id == mod_id; });
    if (mod == m_mods.end()) return false;
    if (!options) {
        m_mod_custom_pages.erase(mod_id);
        ++m_revision;
        return true;
    }
    RegisteredCustomPageBinding binding;
    binding.flags = options->flags;
    binding.page_id = page_id;
    binding.callbacks = options->callbacks;
    binding.user_data = options->user_data;
    binding.modId = mod_id;
    binding.callbacksGate = mod->callbacksGate;
    binding.callbackModule = RetainCallbackModule(options->callbacks.on_render);
    binding.callbackData = std::move(callback_data);
    m_mod_custom_pages[mod_id] = std::move(binding);
    ++m_revision;
    return true;
}

std::optional<RegisteredCustomPageBinding> ModRegistry::GetTabCustomPage(const std::string& mod_id, const std::string& tab_key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto modIt = m_tab_custom_pages.find(mod_id);
    if (modIt == m_tab_custom_pages.end()) return std::nullopt;
    const auto tabIt = modIt->second.find(tab_key);
    if (tabIt == modIt->second.end()) return std::nullopt;
    return tabIt->second;
}

std::optional<RegisteredCustomPageBinding> ModRegistry::GetModCustomPage(const std::string& mod_id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto modIt = m_mod_custom_pages.find(mod_id);
    if (modIt == m_mod_custom_pages.end()) return std::nullopt;
    return modIt->second;
}

bool ModRegistry::OpenCustomPageFromBinding(const std::string& mod_id, const RegisteredCustomPageBinding& binding, bool return_to_game) {
    if (mod_id.empty() || binding.page_id.empty()) return false;
    ActiveCustomPage prev;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        bool mod_enabled = false;
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { mod_enabled = m.enabled && m.callbacksGate == binding.callbacksGate; break; }
        }
        if (!mod_enabled) return false;
        prev = m_custom_page;
        if (prev.entered && m_custom_page_thread != GetCurrentThreadId()) {
            m_pending_page_exits.push_back(prev);
            prev = {};
        }
        m_custom_page.texture.reset();
        m_custom_page.excludeCapture = false;
        m_custom_page.active = true;
        m_custom_page.flags = binding.flags;
        m_gameControls = false;
        m_custom_page.mod_id = mod_id;
        m_custom_page.page_id = binding.page_id;
        m_custom_page.callbacks = binding.callbacks;
        m_custom_page.callbacksGate = binding.callbacksGate;
        m_custom_page.callbackModule = binding.callbackModule;
        m_custom_page.callbackData = binding.callbackData;
        m_custom_page.user_data = binding.user_data;
        m_custom_page.entered = false;
        m_custom_page.return_to_game = return_to_game;
        ++m_revision;
    }
    if (prev.active && prev.entered && prev.callbacks.on_exit) {
        InvokeRegistered(prev.callbacksGate, prev.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    return true;
}

bool ModRegistry::FindRegisteredItem(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, RegisteredItem& out_item,
                                     std::size_t* out_mod_index, std::size_t* out_tab_index,
                                     std::size_t* out_sec_index, std::size_t* out_item_index) {
    if (mod_id.empty() || tab_key.empty() || item_key.empty()) return false;
    std::size_t modIndex = SIZE_MAX;
    std::size_t tabIndex = SIZE_MAX;
    bool needTabs = false;
    bool needContent = false;
    // 热路径单锁直接完成查找；仅在首次懒加载页签或内容时才获取当前语言并补充加载
    // Fast single-lock lookup on the hot path; only fetch language and lazy-load when tabs or content are not yet loaded
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (std::size_t m = 0; m < m_mods.size(); ++m) {
            const auto& mod = m_mods[m];
            if (mod.mod_id != mod_id) continue;
            modIndex = m;
            if (!mod.tabs_loaded) {
                needTabs = true;
                break;
            }
            for (std::size_t t = 0; t < mod.tabs.size(); ++t) {
                const auto& tab = mod.tabs[t];
                if (tab.key != tab_key) continue;
                tabIndex = t;
                if (!tab.content_loaded) {
                    needContent = true;
                    break;
                }
                for (std::size_t s = 0; s < tab.sections.size(); ++s) {
                    const auto& sec = tab.sections[s];
                    for (std::size_t i = 0; i < sec.items.size(); ++i) {
                        const auto& item = sec.items[i];
                        if (item.key == item_key) {
                            out_item = item;
                            if (out_mod_index) *out_mod_index = m;
                            if (out_tab_index) *out_tab_index = t;
                            if (out_sec_index) *out_sec_index = s;
                            if (out_item_index) *out_item_index = i;
                            return true;
                        }
                    }
                }
                return false;
            }
            if (!needContent) return false;
            break;
        }
    }
    if (modIndex == SIZE_MAX) return false;
    const std::string lang = I18nManager::Instance().GetActiveLanguage();
    if (needTabs) {
        EnsureModTabsLoaded(modIndex, lang);
        std::lock_guard<std::mutex> lock(m_mutex);
        for (std::size_t m = 0; m < m_mods.size(); ++m) {
            if (m_mods[m].mod_id != mod_id) continue;
            modIndex = m;
            for (std::size_t t = 0; t < m_mods[m].tabs.size(); ++t) {
                if (m_mods[m].tabs[t].key == tab_key) {
                    tabIndex = t;
                    needContent = !m_mods[m].tabs[t].content_loaded;
                    break;
                }
            }
            break;
        }
    }
    if (tabIndex == SIZE_MAX) return false;
    if (needContent) EnsureTabContentLoaded(modIndex, tabIndex, lang);
    std::lock_guard<std::mutex> lock(m_mutex);
    for (std::size_t m = 0; m < m_mods.size(); ++m) {
        const auto& mod = m_mods[m];
        if (mod.mod_id != mod_id) continue;
        for (std::size_t t = 0; t < mod.tabs.size(); ++t) {
            const auto& tab = mod.tabs[t];
            if (tab.key != tab_key) continue;
            for (std::size_t s = 0; s < tab.sections.size(); ++s) {
                const auto& sec = tab.sections[s];
                for (std::size_t i = 0; i < sec.items.size(); ++i) {
                    const auto& item = sec.items[i];
                    if (item.key == item_key) {
                        out_item = item;
                        if (out_mod_index) *out_mod_index = m;
                        if (out_tab_index) *out_tab_index = t;
                        if (out_sec_index) *out_sec_index = s;
                        if (out_item_index) *out_item_index = i;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// 更新屏幕上可见条目的快照（菜单打开期间由 UI 布局写入）
// Update the on-screen visible-items snapshot (written by the UI layout while the menu is open)
void ModRegistry::UpdateVisibleItemsSnapshot(const std::string& mod_id, std::vector<VisibleItemRecord> items) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_items_mod_id = mod_id;
    m_visible_items = std::move(items);
}

// 清空可见条目快照（菜单关闭时调用）
// Clear the visible-items snapshot (called when the menu closes)
void ModRegistry::ClearVisibleItemsSnapshot() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_items_mod_id.clear();
    m_visible_items.clear();
}

// 把可见条目快照导出为 C 数组（最多 max_count 条），并通过 out_total_count 输出总数
// Export the visible-items snapshot as a C array (up to max_count entries) and report the total via out_total_count
bool ModRegistry::GetVisibleItems(const std::string& mod_id, CrimsonVisibleItemInfo* out_items, std::uint32_t max_count, std::uint32_t* out_total_count) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 其它 Mod 或空快照直接返回总数 0
    // A different mod or an empty snapshot just reports a total of 0
    if (m_visible_items_mod_id != mod_id || m_visible_items.empty()) {
        if (out_total_count) *out_total_count = 0;
        return true;
    }
    if (out_total_count) *out_total_count = static_cast<std::uint32_t>(m_visible_items.size());
    if (out_items && max_count > 0) {
        // 拷贝到调用方缓冲区；键字符串驻留在按模组的池中（节点地址稳定），快照每帧替换后指针仍有效，直到该模组注销
        // Copy into the caller's buffer; key strings are interned in a per-mod pool (stable node addresses), so the pointers
        // survive the per-frame snapshot replacement and stay valid until that mod unregisters
        auto& pool = m_visible_key_pool[mod_id];
        const auto intern = [&pool](const std::string& key) { return pool.insert(key).first->c_str(); };
        const std::size_t n = std::min<std::size_t>(max_count, m_visible_items.size());
        for (std::size_t i = 0; i < n; ++i) {
            out_items[i].tab_key = intern(m_visible_items[i].tab_key);
            out_items[i].item_key = intern(m_visible_items[i].item_key);
            out_items[i].top = m_visible_items[i].top;
            out_items[i].bottom = m_visible_items[i].bottom;
            out_items[i].is_focused = m_visible_items[i].is_focused ? 1 : 0;
            out_items[i].is_hovered = m_visible_items[i].is_hovered ? 1 : 0;
            out_items[i].reserved[0] = 0;
            out_items[i].reserved[1] = 0;
        }
    }
    return true;
}

// 在持锁状态下使宿主模组的 Overlays 页签缓存失效，确保叠加层列表与排序变更立即在 UI 生效
// Invalidate the host mod's Overlays tab cache while locked so layer list/order changes reflect immediately in UI
void ModRegistry::InvalidateHostOverlaysTabLocked() {
    for (auto& m : m_mods) {
        if (m.mod_id != "CrimsonModMenu") continue;
        // 叠加层管理页与诊断页都按图层列表生成行，图层增删或启用状态变化时两页都要重建。
        // Both pages build rows from the layer list and are rebuilt when a layer is added, removed or toggled.
        bool invalidated = false;
        for (auto& t : m.tabs) {
            if (t.key != "Overlays" && t.key != "Diagnostics") continue;
            t.content_loaded = false;
            invalidated = true;
        }
        if (invalidated) m.load_revision = ++m_nextLoadRevision;
        break;
    }
}

// 按字段掩码原子配置，启用状态无需先注册再单独关闭。
// Configure atomically by field mask so initial enablement needs no separate follow-up call.
bool ModRegistry::SetOverlayLayer(const std::string& mod_id, const std::string& layer_id, const CrimsonOverlayLayer* layer,
                                  std::shared_ptr<void> callback_data, CrimsonPresentFn present) {
    if (mod_id.empty() || layer_id.empty()) return false;
    if (!layer) return UnregisterOverlayLayer(mod_id, layer_id);
    if (!layer->fields || (layer->fields & ~(CRIMSON_OVERLAY_ALL | CRIMSON_OVERLAY_GAME_FRAME | CRIMSON_OVERLAY_PRE_FG)) ||
        ((layer->fields & CRIMSON_OVERLAY_PRE_FG) && !(layer->fields & CRIMSON_OVERLAY_CONTENT)) ||
        ((layer->fields & CRIMSON_OVERLAY_CONTENT) && !layer->on_render && !present)) return false;
    const bool update_callback = (layer->fields & CRIMSON_OVERLAY_CONTENT) != 0;
    auto callback_gate = update_callback ? std::make_shared<CallbackGate>() : nullptr;
    auto module = present ? RetainCallbackModule(present) : update_callback ? RetainCallbackModule(layer->on_render) : nullptr;
    std::shared_ptr<void> retired_module, retired_data;
    std::shared_ptr<CallbackGate> retired_gate;
    LayerSnapshot retiredSnapshot;
    std::unique_lock<std::mutex> lock(m_mutex);
    if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; })) return false;
    auto it = std::find_if(m_overlay_layers.begin(), m_overlay_layers.end(), [&](const auto& l) { return l.mod_id == mod_id && l.layer_id == layer_id; });
    if (it == m_overlay_layers.end()) {
        if (!(layer->fields & CRIMSON_OVERLAY_CONTENT)) return false;
        m_overlay_layers.push_back({mod_id, layer_id, layer_id, 0, true, nullptr, nullptr});
        it = std::prev(m_overlay_layers.end());
    }
    if (update_callback) {
        it->display_name = layer->display_name ? layer->display_name : layer_id;
        retiredSnapshot = std::move(m_presentLayersSnapshot);
        retired_gate = std::exchange(it->callbackGate, std::move(callback_gate));
        retired_module = std::exchange(it->callbackModule, std::move(module));
        retired_data = std::exchange(it->callbackData, std::move(callback_data));
        it->render_fn = layer->on_render;
        it->present = present;
        it->user_data = layer->user_data;
    }
    if (layer->fields & CRIMSON_OVERLAY_ORDER) it->z_order = layer->z_order;
    if (layer->fields & CRIMSON_OVERLAY_ENABLED) it->enabled = layer->enabled != 0;
    InvalidateHostOverlaysTabLocked();
    ++m_revision;
    lock.unlock();
    // 旧回调门控在锁外拆除：替换返回前等待进行中的旧回调结束，之后旧回调不再进入。
    // The old callback gate is retired outside the lock: in-flight old callbacks finish before the replacement returns, and no old callback enters afterwards.
    RetireCallback(retired_gate);
    return true;
}

int ModRegistry::OverlayState(const std::string& mod_id, const std::string& layer_id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& layer : m_overlay_layers)
        if (layer.mod_id == mod_id && layer.layer_id == layer_id) return layer.enabled ? 2 : 1;
    return 0;
}

// 注册（或更新）游戏叠加层；同一 mod_id+layer_id 会覆盖旧记录
// Register (or update) an overlay layer; the same mod_id+layer_id overwrites the old entry
bool ModRegistry::RegisterOverlayLayer(const std::string& mod_id, const std::string& layer_id, const std::string& display_name,
                                       std::int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data) {
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    layer.display_name = display_name.empty() ? nullptr : display_name.c_str();
    layer.on_render = render_fn;
    layer.user_data = user_data;
    layer.z_order = z_order;
    return SetOverlayLayer(mod_id, layer_id, &layer);
}

// 注销指定的叠加层
// Unregister the given overlay layer
bool ModRegistry::UnregisterOverlayLayer(const std::string& mod_id, const std::string& layer_id) {
    LayerSnapshot retiredSnapshot;
    RegisteredOverlayLayer retired;
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto layer = std::find_if(m_overlay_layers.begin(), m_overlay_layers.end(), [&](const auto& l) {
        return l.mod_id == mod_id && l.layer_id == layer_id;
    });
    if (layer == m_overlay_layers.end()) return false;
    retiredSnapshot = std::move(m_presentLayersSnapshot);
    retired = std::move(*layer);
    m_overlay_layers.erase(layer);
    InvalidateHostOverlaysTabLocked();
    ++m_revision;
    lock.unlock();
    // 门控在锁外拆除：注销返回前等待进行中的回调结束，之后旧回调不再进入。
    // The gate is retired outside the lock: in-flight callbacks finish before unregister returns, and no old callback enters afterwards.
    RetireCallback(retired.callbackGate);
    return true;
}

// 修改叠加层的 z 序
// Change the overlay layer's z-order
bool ModRegistry::SetOverlayLayerOrder(const std::string& mod_id, const std::string& layer_id, std::int32_t z_order) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.z_order = z_order;
            InvalidateHostOverlaysTabLocked();
            ++m_revision;
            return true;
        }
    }
    return false;
}

// 上移或下移叠加层排序（direction < 0 上移，> 0 下移）
// Move an overlay layer order up or down (direction < 0 moves up, > 0 moves down)
bool ModRegistry::MoveOverlayLayerOrder(const std::string& mod_id, const std::string& layer_id, int direction) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_overlay_layers.size() <= 1) return false;
    // 先按当前 z_order 排序
    // Sort by current z_order first
    std::stable_sort(m_overlay_layers.begin(), m_overlay_layers.end(), [](const auto& a, const auto& b) {
        return a.z_order < b.z_order;
    });
    // 规整为稠密递增序（步长 10）
    // Re-normalize to dense increasing sequence (step 10)
    for (std::size_t i = 0; i < m_overlay_layers.size(); ++i) {
        m_overlay_layers[i].z_order = static_cast<int>(i) * 10;
    }
    // 查找目标层
    // Locate target layer
    std::size_t targetIdx = SIZE_MAX;
    for (std::size_t i = 0; i < m_overlay_layers.size(); ++i) {
        if (m_overlay_layers[i].mod_id == mod_id && m_overlay_layers[i].layer_id == layer_id) {
            targetIdx = i;
            break;
        }
    }
    if (targetIdx == SIZE_MAX) return false;
    if (direction < 0 && targetIdx > 0) {
        std::swap(m_overlay_layers[targetIdx], m_overlay_layers[targetIdx - 1]);
        std::swap(m_overlay_layers[targetIdx].z_order, m_overlay_layers[targetIdx - 1].z_order);
        InvalidateHostOverlaysTabLocked();
        ++m_revision;
        return true;
    } else if (direction > 0 && targetIdx + 1 < m_overlay_layers.size()) {
        std::swap(m_overlay_layers[targetIdx], m_overlay_layers[targetIdx + 1]);
        std::swap(m_overlay_layers[targetIdx].z_order, m_overlay_layers[targetIdx + 1].z_order);
        InvalidateHostOverlaysTabLocked();
        ++m_revision;
        return true;
    }
    return false;
}

// 启用/禁用叠加层
// Enable or disable the overlay layer
bool ModRegistry::SetPageTexture(const char* mod, std::shared_ptr<hook::StreamPreview> texture) {
    std::lock_guard lock(m_mutex);
    if (!mod || !m_custom_page.active || m_custom_page.mod_id != mod ||
        !(m_custom_page.flags & CRIMSON_PAGE_PREVIEW))
        return false;
    m_custom_page.texture = std::move(texture);
    return true;
}

bool ModRegistry::SetCaptureExclusion(const char* mod, const char* layer, bool exclude) {
    if (!mod)
        return false;
    std::lock_guard lock(m_mutex);
    if (!layer) {
        if (!m_custom_page.active || m_custom_page.mod_id != mod || !(m_custom_page.flags & CRIMSON_PAGE_PREVIEW))
            return false;
        m_custom_page.excludeCapture = exclude;
        return true;
    }
    for (auto& l : m_overlay_layers) {
        if (l.mod_id != mod || l.layer_id != layer || !l.render_fn)
            continue;
        l.excludeCapture = exclude;
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetOverlayLayerEnabled(const std::string& mod_id, const std::string& layer_id, bool enabled) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.enabled = enabled;
            InvalidateHostOverlaysTabLocked();
            ++m_revision;
            return true;
        }
    }
    return false;
}

// 返回按 z_order 升序排列的叠加层快照（先在锁内拷贝，再在锁外排序）
// Return overlay layers sorted by ascending z_order (copied under the lock, sorted outside it)
std::vector<RegisteredOverlayLayer> ModRegistry::GetOverlayLayersSnapshot() const {
    std::vector<RegisteredOverlayLayer> out;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        out = m_overlay_layers;
    }
    // 拷贝完成后在锁外按 z_order 稳定排序
    // Stable-sort by z_order outside the lock after copying
    std::stable_sort(out.begin(), out.end(), [](const RegisteredOverlayLayer& a, const RegisteredOverlayLayer& b) {
        return a.z_order < b.z_order;
    });
    return out;
}

// 是否存在已启用且带渲染回调的叠加层（用于决定是否渲染叠加层）
// Whether any enabled layer with a render callback exists (decides whether overlays are rendered)
bool ModRegistry::HasPresentLayers() const {
    std::lock_guard lock(m_mutex);
    return std::any_of(m_overlay_layers.begin(), m_overlay_layers.end(), [](const auto& l) { return l.present != nullptr; });
}

// 两条绘制路径共享有序快照。替换与注销时立即移出旧缓存，在锁外释放，正在执行的回调仍持有自己的引用。
// Both draw paths share a sorted snapshot. Replacement and removal retire it immediately outside the lock while active callbacks retain their references.
ModRegistry::LayerSnapshot ModRegistry::AcquireLayerSnapshot() {
    LayerSnapshot snapshot, retiredSnapshot;
    {
        std::lock_guard lock(m_mutex);
        if (!m_presentLayersSnapshot || m_presentLayersSnapshotRevision != m_revision) {
            auto rebuilt = std::make_shared<std::vector<PresentLayerSnapshotEntry>>();
            rebuilt->reserve(m_overlay_layers.size());
            for (const auto& layer : m_overlay_layers)
                rebuilt->push_back({layer, ModDisabledLocked(layer.mod_id)});
            std::stable_sort(rebuilt->begin(), rebuilt->end(), [](const auto& a, const auto& b) {
                return a.layer.z_order < b.layer.z_order;
            });
            retiredSnapshot = std::exchange(m_presentLayersSnapshot, std::move(rebuilt));
            m_presentLayersSnapshotRevision = m_revision;
        }
        snapshot = m_presentLayersSnapshot;
    }
    return snapshot;
}

void ModRegistry::RenderPresentLayers(const CrimsonPresentFrame& frame) {
    const auto snapshot = AcquireLayerSnapshot();
    LARGE_INTEGER frequency{};
    const bool measure = !snapshot->empty() && !frame.before_resize && Diagnostics::Instance().Enabled() &&
                         QueryPerformanceFrequency(&frequency) != 0 && frequency.QuadPart > 0;
    for (const auto& entry : *snapshot) {
        const auto& l = entry.layer;
        // 与原实现同一口径过滤：无 present 回调的层不参与；before_resize 帧忽略启用与禁用状态
        // Same filtering convention as the original: layers without a present callback never participate;
        // before_resize frames ignore enabled/disabled state
        if (!l.present) continue;
        if (!frame.before_resize && (!l.enabled || entry.mod_disabled)) continue;
        // 进出回调经门控登记活动计数，拆除方等待计数归零后才返回。
        // Callback entry and exit register the active count through the gate; teardown returns only after the count drains.
        CallbackScope callback_scope(l.callbackGate);
        if (!callback_scope.entered) continue;
        LARGE_INTEGER start{}, end{};
        const bool timed = measure && QueryPerformanceCounter(&start);
        InvokeModCallback(l.mod_id, "overlay.present", SafeInvokePresent, l.present, l.layer_id.c_str(), &frame, l.user_data);
        if (timed && QueryPerformanceCounter(&end))
            Diagnostics::Instance().RecordOverlayCallback(l.mod_id.c_str(), l.layer_id.c_str(),
                end.QuadPart - start.QuadPart, frequency.QuadPart);
    }
}

bool ModRegistry::HasEnabledOverlayLayers() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& l : m_overlay_layers) {
        if (l.enabled && l.render_fn && !ModDisabledLocked(l.mod_id)) return true;
    }
    return false;
}

// 按 z_order 依次渲染所有已启用的叠加层
// Render all enabled overlay layers in z_order
void ModRegistry::RenderOverlayLayers(const CrimsonOverlayRenderContext& ctx, void* drawingTarget, void* excludedTarget) {
    const auto snapshot = AcquireLayerSnapshot();
    // 命令层只接收元数据，旧图形指针仅在内部作用域使用。
    // Command layers receive metadata. Legacy graphics pointers stay within the internal draw scope.
    auto frame = ctx;
    frame.d2d1_render_target = nullptr;
    frame.dwrite_factory = nullptr;
    frame.font_collection = nullptr;
    LARGE_INTEGER qpcFrequency{};
    const bool measure = Diagnostics::Instance().Enabled() && QueryPerformanceFrequency(&qpcFrequency) != 0 &&
                         qpcFrequency.QuadPart > 0;
    for (const auto& entry : *snapshot) {
        const auto& l = entry.layer;
        if (entry.mod_disabled) continue;
        // 跳过禁用或没有渲染回调的层
        // Skip disabled layers or layers without a render callback
        if (!l.enabled || !l.render_fn) continue;
        // 进出回调经门控登记活动计数，拆除方等待计数归零后才返回。
        // Callback entry and exit register the active count through the gate; teardown returns only after the count drains.
        CallbackScope callback_scope(l.callbackGate);
        if (!callback_scope.entered) continue;
        // 只在诊断开启时取时钟，关闭时渲染循环不增加额外开销
        // Read the clock only while diagnostics are enabled so a disabled run adds no render-loop cost
        LARGE_INTEGER started{};
        if (measure) QueryPerformanceCounter(&started);
        // 旧图形槽位始终保持空指针；宿主仅在内部作用域借出当前 GPU 绘制目标。
        // The legacy graphics field stays null; the host borrows the current GPU drawing target only inside this internal scope.
        if (l.excludeCapture && !excludedTarget) continue;
        cmm::api::DrawScope drawScope(l.excludeCapture ? excludedTarget :
            (drawingTarget ? drawingTarget : ctx.d2d1_render_target));
        cmm::api::SubmissionTagScope tagScope(l.mod_id.c_str(), l.layer_id.c_str());
        InvokeModCallback(l.mod_id, "overlay.on_render", SafeInvokeOverlayRender, l.render_fn, l.layer_id.c_str(), &frame, l.user_data);
        if (measure) {
            LARGE_INTEGER finished{};
            QueryPerformanceCounter(&finished);
            Diagnostics::Instance().RecordOverlayCallback(l.mod_id.c_str(), l.layer_id.c_str(),
                finished.QuadPart - started.QuadPart, qpcFrequency.QuadPart);
        }
    }
}

// 把条目当前值格式化为展示文本（按控件类型本地化）
// Format an item's current value into display text (localized per control type)
std::string ModRegistry::FormatItemValue(const RegisteredItem& item) {
    switch (item.control_type) {
        // 开关显示本地化的 ON/OFF
        // Toggle shows localized ON/OFF
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_REORDER_ITEM:
            return item.current_value.bool_val
                       ? I18nManager::Instance().GetText("cmm_val_on", "ON")
                       : I18nManager::Instance().GetText("cmm_val_off", "OFF");
        // 数值按 value_format 格式化（整数缺省 %d，浮点缺省 %.2f）
        // Format numbers with value_format (int defaults to %d, float to %.2f)
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER: {
            char buf[64]{};
            // 格式串按 is_integer 校验过，因此按 is_integer 选择参数类型并转换取值。
            // The format was validated against is_integer, so pick the argument type by is_integer and convert the value.
            const auto& v = item.current_value;
            if (item.is_integer) {
                const char* fmt = item.value_format.empty() ? "%d" : item.value_format.c_str();
                const int n = v.type == CRIMSON_VALUE_FLOAT ? static_cast<int>(std::lround(v.float_val)) : v.int_val;
                std::snprintf(buf, sizeof(buf), fmt, n);
            } else {
                const char* fmt = item.value_format.empty() ? "%.2f" : item.value_format.c_str();
                const double n = v.type == CRIMSON_VALUE_INT ? static_cast<double>(v.int_val) : static_cast<double>(v.float_val);
                std::snprintf(buf, sizeof(buf), fmt, n);
            }
            return buf;
        }
        // 下拉/枚举按钮显示当前选项文本，越界时退化为整数序号
        // Dropdown/enum-button shows the current option's text, falling back to the integer index when out of range
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON: {
            if (!item.options.empty()) {
                std::size_t idx = static_cast<std::size_t>(std::max<std::int32_t>(0, item.current_value.int_val));
                if (idx < item.options.size()) return item.options[idx];
            }
            return std::to_string(item.current_value.int_val);
        }
        // 绑定为空时显示本地化的“未绑定”
        // Show the localized "Unbound" when the binding is empty
        case CRIMSON_CONTROL_KEYBIND:
        case CRIMSON_CONTROL_GAMEPAD_BIND:
            return item.current_value.str_val.empty()
                       ? I18nManager::Instance().GetText("cmm_val_unbound", "Unbound")
                       : item.current_value.str_val;
        // 按钮显示按钮文本，缺省为本地化的“执行”
        // Button shows its button_text, defaulting to the localized "Run"
        case CRIMSON_CONTROL_BUTTON:
            return item.button_text.empty()
                       ? I18nManager::Instance().GetText("cmm_btn_trigger", "Run")
                       : item.button_text;
        // 文本为空时显示占位符
        // Show the placeholder when the text is empty
        case CRIMSON_CONTROL_TEXT:
        case CRIMSON_CONTROL_MULTILINE_TEXT:
            return item.current_value.str_val.empty() ? item.placeholder : item.current_value.str_val;
        case CRIMSON_CONTROL_FONT:
            if (item.current_value.str_val == "Auto") return I18nManager::Instance().GetText("cmm_font_auto");
            if (item.current_value.str_val == "Game") return I18nManager::Instance().GetText("cmm_font_game");
            return item.current_value.str_val;
        // 日期为空时给默认值 2026-01-01
        // Default date 2026-01-01 when empty
        case CRIMSON_CONTROL_DATE:
            return item.current_value.str_val.empty() ? "2026-01-01" : item.current_value.str_val;
        // 时间为空时给默认值 12:00:00
        // Default time 12:00:00 when empty
        case CRIMSON_CONTROL_TIME:
            return item.current_value.str_val.empty() ? "12:00:00" : item.current_value.str_val;
        case CRIMSON_CONTROL_COLOR_RGB:
            return std::format("#{:02X}{:02X}{:02X}",
                               item.current_value.color_val.r,
                               item.current_value.color_val.g,
                               item.current_value.color_val.b);
        // 颜色格式化为 #RRGGBBAA
        // Format the color as #RRGGBBAA
        case CRIMSON_CONTROL_COLOR:
            return std::format("#{:02X}{:02X}{:02X}{:02X}",
                               item.current_value.color_val.r,
                               item.current_value.color_val.g,
                               item.current_value.color_val.b,
                               item.current_value.color_val.a);
        // 长文本不在列表行内展示
        // Long text is not shown inline in the row
        case CRIMSON_CONTROL_LONG_TEXT:
            return "";
        // 其它类型按 INT 或字符串兜底
        // Other types fall back to int or string
        default:
            if (item.current_value.type == CRIMSON_VALUE_INT) return std::to_string(item.current_value.int_val);
            return item.current_value.str_val;
    }
}

} // cmm 命名空间结束
// End of namespace cmm
