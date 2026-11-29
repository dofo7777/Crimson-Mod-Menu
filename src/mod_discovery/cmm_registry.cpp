// Crimson Mod Menu 模组注册中心实现：Mod 注册/注销、页签与设置项的按需懒加载、设置变更分发、自定义页面/自绘行/叠加层生命周期
// Crimson Mod Menu mod-registry implementation: mod registration, lazy loading of tabs/items, setting-change dispatch, custom page/row/overlay lifecycles
#include "cmm_control_values.h"
#include "cmm_numeric_step.h"
#include "cmm_registry.h"
#include "cmm_mod_persistence.h"
#include "crimson_mod_menu_helpers.hpp"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"
#include "../core/cmm_callback_watchdog.h"
#include "../overlay/cmm_overlay.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>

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
    const auto icon = mod.item_icons.find(tab + "\n" + item.key);
    item.icon = icon == mod.item_icons.end() ? nullptr : icon->second;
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
    return t >= CRIMSON_CONTROL_TOGGLE && t <= CRIMSON_CONTROL_FONT;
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
// 安全调用 Mod 的 get_mod_info 回调
// Safely invoke the mod's get_mod_info callback
int SafeInvokeGetInfo(CrimsonModGetInfoFn fn, const char* lang, CrimsonModInfo* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_homepage 回调
// Safely invoke the mod's get_homepage callback
int SafeInvokeGetHomepage(CrimsonModGetHomepageFn fn, const char* lang, CrimsonModHomepage* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_tabs 回调
// Safely invoke the mod's get_tabs callback
int SafeInvokeGetTabs(CrimsonModGetTabsFn fn, const char* lang, CrimsonModTabList* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
// 安全调用 Mod 的 get_tab_content 回调
// Safely invoke the mod's get_tab_content callback
int SafeInvokeGetTabContent(CrimsonModGetTabContentFn fn, const char* tab, const char* lang, CrimsonModTabContent* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(tab, lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// 安全分发 on_setting_changed 回调（tab_key 缺省时传空串）
// Safely dispatch on_setting_changed (tab_key falls back to an empty string)
void SafeInvokeChanged(CrimsonModOnSettingChangedFn fn,
                       const char* tab_key,
                       const char* item_key,
                       const CrimsonSettingValue* val,
                       void* user_data) noexcept {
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
                             void* user_data) noexcept {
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
                             void* user_data) noexcept {
    if (!fn || !item_key) return;
    __try {
        fn(tab_key ? tab_key : "", item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_button_clicked raised an exception for key=%s", item_key);
    }
}

// 安全调用 reset_defaults 回调（tab_key 可为 nullptr 表示全部页签）
// Safely invoke reset_defaults (tab_key may be nullptr for all tabs)
void SafeInvokeResetDefaults(CrimsonModResetDefaultsFn fn, const char* tab_key, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(tab_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod reset_defaults raised an exception");
    }
}

// 安全调用 on_save_config 批量保存回调
// Safely invoke the on_save_config bulk-save callback
bool SafeInvokeSaveConfig(CrimsonModSaveConfigFn fn, const CrimsonModConfigEntry* entries, std::uint32_t count, void* user_data) noexcept {
    if (!fn) return false;
    __try {
        fn(entries, count, user_data);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_save_config raised an exception");
        return false;
    }
}

// 安全调用自绘行 on_custom_row_enter
// Safely invoke custom-row on_custom_row_enter
void SafeInvokeCustomRowEnter(CrimsonModCustomRowEnterFn fn, const char* tab_key, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_enter raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_exit
// Safely invoke custom-row on_custom_row_exit
void SafeInvokeCustomRowExit(CrimsonModCustomRowExitFn fn, const char* tab_key, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_exit raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_render
// Safely invoke custom-row on_custom_row_render
void SafeInvokeCustomRowRender(CrimsonModCustomRowRenderFn fn, const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_render raised an exception for %s/%s", tab_key, item_key);
    }
}

// 安全调用自绘行 on_custom_row_input，返回事件是否被消费
// Safely invoke custom-row on_custom_row_input; returns whether the event was consumed
int SafeInvokeCustomRowInput(CrimsonModCustomRowInputFn fn, const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* ev, void* user_data) noexcept {
    if (!fn) return 0;
    __try { return fn(tab_key, item_key, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_input raised an exception for %s/%s", tab_key, item_key);
        return 0;
    }
}

// 安全调用自定义页面 on_enter
// Safely invoke custom-page on_enter
void SafeInvokeCustomPageEnter(void (*fn)(const char*, void*), const char* page_id, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_enter raised an exception for %s", page_id);
    }
}

// 安全调用自定义页面 on_render
// Safely invoke custom-page on_render
void SafeInvokeCustomPageRender(void (*fn)(const char*, const CrimsonCustomRenderContext*, void*), const char* page_id, const CrimsonCustomRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_render raised an exception for %s", page_id);
    }
}

// 安全调用自定义页面 on_input，返回事件是否被消费
// Safely invoke custom-page on_input; returns whether the event was consumed
int SafeInvokeCustomPageInput(int (*fn)(const char*, const CrimsonCustomInputEvent*, void*), const char* page_id, const CrimsonCustomInputEvent* ev, void* user_data) noexcept {
    if (!fn) return 0;
    __try { return fn(page_id, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_input raised an exception for %s", page_id);
        return 0;
    }
}

// 安全调用自定义页面 on_exit
// Safely invoke custom-page on_exit
void SafeInvokeCustomPageExit(void (*fn)(const char*, void*), const char* page_id, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_exit raised an exception for %s", page_id);
    }
}

// 安全调用叠加层 render_fn
// Safely invoke an overlay layer's render_fn
void SafeInvokeOverlayRender(CrimsonModOverlayRenderFn fn, const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(layer_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod overlay render_fn raised an exception for %s", layer_id);
    }
}

// 安全调用注册中心登记的按钮回调
// Safely invoke a registry-registered button handler
void SafeInvokeButtonHandler(CrimsonModButtonCallbackFn fn, const char* mod_id, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(mod_id, item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Registered button handler raised an exception for %s/%s", mod_id, item_key);
    }
}

// 安全调用注册中心登记的条目激活回调
// Safely invoke a registry-registered item-activated handler
void SafeInvokeActivatedHandler(CrimsonModItemActivatedFn fn, const char* mod_id, const char* tab_key, const char* item_key, void* user_data) noexcept {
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
                !AllowedBinding(mod, tab, item, found->second.str_val) ||
                SameSettingValue(item.current_value, found->second)) continue;
            item.current_value = found->second;
            changes.push_back({tab, item.key, found->second});
        }
    }
}

// 存储值与模组提供的值不同时通知模组，使其运行时状态与菜单一致。
// Notify the mod when a stored value differs from the value it supplied, keeping its runtime state in line with the menu.
void NotifyStoredChanges(const std::string& mod_id, CrimsonModOnSettingChangedFn fn, void* user_data,
                         const std::vector<StoredChange>& changes) {
    if (!fn) return;
    for (const auto& change : changes) {
        CrimsonSettingValue c_val = change.value.ToC();
        InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, fn, change.tab_key.c_str(),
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
    item.value_format = SafeStr(c_item.constraints.value_format);
    item.options.clear();
    if (c_item.constraints.option_count > 256) return false;
    if (c_item.constraints.options && c_item.constraints.option_count > 0) {
        for (std::uint32_t o = 0; o < c_item.constraints.option_count; ++o) {
            item.options.push_back(SafeStr(c_item.constraints.options[o]));
        }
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

} // 匿名命名空间结束
// End of anonymous namespace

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
ModRegistry& ModRegistry::Instance() {
    static ModRegistry s_instance;
    return s_instance;
}

// 清空全部已注册 Mod 并递增版本号
// Clear all registered mods and bump the revision counter
void ModRegistry::Clear() {
    std::lock_guard serial(m_hotkey_mutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    RemoveHotkeysLocked(nullptr);
    m_mods.clear();
    m_overlay_layers.clear();
    m_dialogs.clear();
    m_dialog_results.clear();
    m_custom_page = {};
    m_pending_page_exits.clear();
    m_custom_page_thread = 0;
    ++m_revision;
}

// 注册（或同名替换）一个 Mod；先校验 ABI 版本与 mod_id 合法性
// Register (or replace) a mod after validating its ABI version and mod_id
bool ModRegistry::RegisterMod(const CrimsonModRegistration* reg) {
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

    std::lock_guard serial(m_hotkey_mutex);
    RegisteredMod mod;
    mod.mod_id = reg->mod_id;
    mod.fallback_name = SafeStr(reg->fallback_name ? reg->fallback_name : reg->mod_id);
    mod.mod_name = mod.fallback_name;
    mod.mod_version = SafeStr(reg->mod_version);
    mod.mod_author = SafeStr(reg->mod_author);
    mod.has_homepage = (reg->has_homepage != 0);
    mod.user_data = reg->user_data;
    mod.callbackModule = RetainCallbackModule(reg->get_tab_content ? reinterpret_cast<void(*)()>(reg->get_tab_content) : reinterpret_cast<void(*)()>(reg->get_mod_info));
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

    std::lock_guard<std::mutex> lock(m_mutex);
    bool replaced = false;
    for (auto& existing : m_mods) {
        if (existing.mod_id == mod.mod_id) {
            RemoveHotkeysLocked(&mod.mod_id);
            // 同名重注册时保留已登记的按钮/激活回调
            // Preserve previously registered button/activated handlers on re-registration
            mod.button_handlers = std::move(existing.button_handlers);
            mod.activated_handlers = std::move(existing.activated_handlers);
            existing = std::move(mod);
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        m_mods.push_back(std::move(mod));
    }
    ++m_revision;
    return true;
}

// 注销 Mod，并级联清理其叠加层、自定义页面与可见项快照
// Unregister a mod and cascade-clean its overlay layers, custom page and visible-item snapshot
bool ModRegistry::UnregisterMod(const std::string& mod_id) {
    std::lock_guard serial(m_hotkey_mutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    RemoveHotkeysLocked(&mod_id);
    const auto prev = m_mods.size();
    std::erase_if(m_dialogs, [&](const auto& d) { return d->mod_id == mod_id; });
    std::erase_if(m_dialog_results, [&](const auto& d) { return d.first->mod_id == mod_id; });
    std::erase_if(m_mods, [&](const RegisteredMod& m) { return m.mod_id == mod_id; });
    std::erase_if(m_overlay_layers, [&](const RegisteredOverlayLayer& l) { return l.mod_id == mod_id; });
    std::erase_if(m_pending_page_exits, [&](const ActiveCustomPage& page) { return page.mod_id == mod_id; });
    if (m_custom_page.active && m_custom_page.mod_id == mod_id) {
        m_custom_page = {};
    }
    if (m_visible_mod_id == mod_id) {
        m_visible_mod_id.clear();
        m_visible_items.clear();
    }
    if (m_mods.size() != prev) {
        ++m_revision;
        return true;
    }
    return false;
}

// 按需加载 Mod 列表展示所需的名称/描述（按语言缓存，避免重复调用 Mod）
// Lazily load mod-list name/description per language (cached to avoid repeated mod calls)
void ModRegistry::EnsureModListInfoLoaded(const std::string& lang_code) {
    // 待加载项先在锁内收集，之后在锁外调用 Mod 回调
    // Pending entries are collected under the lock, then invoked outside it
    struct Pending {
        std::string mod_id;
        CrimsonModGetInfoFn fn = nullptr;
        void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    };
    std::vector<Pending> todo;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (!m.info_loaded || m.info_lang_code != lang_code) {
                if (m.get_mod_info) {
                    todo.push_back({ m.mod_id, m.get_mod_info, m.user_data, m.callbackModule });
                }
            }
        }
    }

    // 在锁外调用 get_mod_info，再回锁写入结果，避免回调重入死锁
    // Invoke get_mod_info outside the lock, then write results back under the lock to avoid deadlock on re-entry
    for (const auto& p : todo) {
        CrimsonModInfo info{};
        if (InvokeModCallback(p.mod_id, "get_mod_info", SafeInvokeGetInfo, p.fn, lang_code.c_str(), &info, p.user_data)) {
            std::string name = SafeStr(info.mod_name);
            std::string desc = SafeStr(info.mod_description);
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& m : m_mods) {
                if (m.mod_id == p.mod_id) {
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
    bool has_homepage = false;
    CrimsonModGetTabsFn fn = nullptr;
    CrimsonModGetHomepageFn home_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    bool need_tabs = false;
    bool need_home = false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return;
        const auto& m = m_mods[mod_index];
        mod_id = m.mod_id;
        has_homepage = m.has_homepage;
        fn = m.get_tabs;
        home_fn = m.get_homepage;
        user_data = m.user_data;
        callbackModule = m.callbackModule;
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
            if (InvokeModCallback(mod_id, "get_tabs", SafeInvokeGetTabs, fn, lang_code.c_str(), &c_list, user_data) && c_list.tab_count > 0 && c_list.tabs) {
                // 页签数量硬上限 7，防止恶意 Mod 夸大
                // Hard cap of 7 tabs to guard against malicious mods
                const std::uint32_t count = std::min<std::uint32_t>(c_list.tab_count, 7u);
                for (std::uint32_t t = 0; t < count; ++t) {
                    RegisteredTab rt;
                    rt.key = c_list.tabs[t].key ? SafeStr(c_list.tabs[t].key) : std::format("tab_{}", t);
                    rt.title = c_list.tabs[t].title ? SafeStr(c_list.tabs[t].title) : rt.key;
                    new_tabs.push_back(std::move(rt));
                }
            }
        }
        tabs_ok = true;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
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
    std::string mod_id;
    std::string tab_key;
    CrimsonModGetTabContentFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return;
        const auto& m = m_mods[mod_index];
        if (tab_index >= m.tabs.size()) return;
        const auto& t = m.tabs[tab_index];
        if (t.is_homepage || (t.content_loaded && t.loaded_lang_code == lang_code)) return;
        if (!m.get_tab_content) return;
        mod_id = m.mod_id;
        tab_key = t.key;
        fn = m.get_tab_content;
        user_data = m.user_data;
        callbackModule = m.callbackModule;
    }

    CrimsonModTabContent c_content{};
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
            if (found || m.mod_id != mod_id) continue;
            for (auto& t : m.tabs) {
                if (t.key == tab_key) {
                    for (auto& section : parsed)
                        for (auto& item : section.items) ApplyTableCellStyles(m, tab_key, item);
                    ApplyStoredValues(m, tab_key, parsed, stored.get(), changes);
                    t.sections = std::move(parsed);
                    t.content_loaded = true;
                    t.loaded_lang_code = lang_code;
                    ++m_revision;
                    changed_fn = m.on_setting_changed;
                    user_data = m.user_data;
                    callbackModule = m.callbackModule;
                    found = true;
                    break;
                }
            }
        }
    }
    if (found) NotifyStoredChanges(mod_id, changed_fn, user_data, changes);
}

// 使指定页签（tab_key 为空表示全部）的缓存失效，下次访问时重新向 Mod 拉取
// Invalidate the cached content of the given tab (empty tab_key = all) so it is re-fetched from the mod next time
bool ModRegistry::RefreshTab(const std::string& mod_id, const std::string& tab_key) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        if (tab_key.empty()) {
            m.tabs_loaded = false;
            m.homepage.loaded = false;
            for (auto& t : m.tabs) {
                t.content_loaded = false;
            }
            ++m_revision;
            return true;
        }
        for (auto& t : m.tabs) {
            if (t.key == tab_key) {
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
            vk > 255 || (pad && ((pad & (pad - 1)) || (pad & ~0xf3f0u))) ||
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
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& mod : m_mods) if (mod.mod_id == mod_id) {
            if (std::none_of(mod.tabs.begin(), mod.tabs.end(), [&](const auto& page) { return page.key == tab; })) return false;
            const auto found = mod.tab_actions.find(tab);
            if (found == mod.tab_actions.end() || std::none_of(found->second.begin(), found->second.end(),
                [&](const auto& action) { return action.key == key && action.enabled; })) return false;
            callback = mod.on_button_clicked; user = mod.user_data; module = mod.callbackModule;
            break;
        }
    }
    if (!callback) return false;
    InvokeModCallback(mod_id, "tab_action", SafeInvokeButtonClicked, callback, tab.c_str(), key.c_str(), user);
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

bool ModRegistry::SetItemIcon(const std::string& mod_id, const std::string& tab, const std::string& key, const CrimsonItemIcon* input) {
    if (!SafeModId(mod_id) || !SafeIniName(tab) || !SafeIniName(key)) return false;
    std::shared_ptr<ItemIcon> owned;
    if (input) {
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
            old->second->height == owned->height && old->second->bgra_with_shadow == owned->bgra_with_shadow) return true;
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
                                     const OwnedSettingValue& new_value) {
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::string resolved_tab;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& mod : m_mods) {
            if (mod.mod_id != mod_id) continue;
            for (auto& tab : mod.tabs) {
                if (!tab_key.empty() && tab.key != tab_key) continue;
                for (auto& sec : tab.sections) {
                    for (auto& item : sec.items) {
                        if (item.key == item_key) {
                            // 只读项或非法值直接拒绝
                            // Reject read-only items or invalid values
                            if (item.read_only || !ValidValue(item, new_value) || !AllowedBinding(mod,tab.key,item,new_value.str_val)) return false;
                            RememberRestartBaseline(mod, tab.key, item);
                            item.current_value = new_value;
                            if (!mod.managed_tabs.contains(tab.key)) mod.has_unsaved_changes = true;
                            ++m_revision;
                            fn = mod.on_setting_changed;
                            user_data = mod.user_data;
        callbackModule = mod.callbackModule;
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
        CrimsonSettingValue c_val = new_value.ToC();
        InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, fn, resolved_tab.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

// 触发条目激活事件：先调用 Mod 自身的 on_item_activated，再调用注册中心登记的激活回调
// Fire the item-activated event: the mod's own on_item_activated first, then registry-registered handlers
bool ModRegistry::NotifyItemActivated(std::size_t mod_index,
                                      std::size_t tab_index,
                                      std::size_t section_index,
                                      std::size_t item_index) {
    std::string mod_id, tab_key, item_key;
    CrimsonModOnItemActivatedFn act_fn = nullptr;
    ItemActivatedHandler item_act{};
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        const auto& mod = m_mods[mod_index];
        if (tab_index >= mod.tabs.size()) return false;
        const auto& tab = mod.tabs[tab_index];
        if (section_index >= tab.sections.size()) return false;
        const auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;
        mod_id = mod.mod_id;
        tab_key = tab.key;
        item_key = sec.items[item_index].key;
        act_fn = mod.on_item_activated;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        if (auto it = mod.activated_handlers.find(item_key); it != mod.activated_handlers.end()) {
            item_act = it->second;
        }
    }
    if (act_fn) InvokeModCallback(mod_id, "on_item_activated", SafeInvokeItemActivated, act_fn, tab_key.c_str(), item_key.c_str(), user_data);
    if (item_act.fn) InvokeModCallback(mod_id, "item.on_activated", SafeInvokeActivatedHandler, item_act.fn, mod_id.c_str(), tab_key.c_str(), item_key.c_str(), item_act.user_data);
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
                                   const char* expected_mod, const char* expected_tab, const char* expected_item) {
    std::string mod_id, tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonControlType ctrlType = CRIMSON_CONTROL_TOGGLE;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    CrimsonModOnButtonClickedFn btn_fn = nullptr;
    ButtonHandler btn_handler{};
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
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
        if (expected_item && (sec.hidden || sec.items[item_index].hidden || sec.items[item_index].key != expected_item)) return false;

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
                float cur = item.is_integer
                    ? static_cast<float>(item.current_value.int_val)
                    : item.current_value.float_val;
                float next = AdvanceNumericStep(cur,item.min_value,item.max_value,item.step,dir);
                // delta==0 时越上界回绕到最小值，否则钳制到最大值
                // delta==0 wraps to min_value on overflow, otherwise clamps to max_value
                if (delta_direction==0 && cur>=item.max_value) next=item.min_value;
                else if (next < item.min_value) next = item.min_value;
                if (item.is_integer) {
                    item.current_value.type = CRIMSON_VALUE_INT;
                    item.current_value.int_val = static_cast<std::int32_t>(std::lround(next));
                } else {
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
                    int count = static_cast<int>(item.options.size());
                    int cur = item.current_value.int_val;
                    int dir = (delta_direction < 0) ? -1 : 1;
                    int next = (cur + dir + count) % count;
                    item.current_value.type = CRIMSON_VALUE_INT;
                    item.current_value.int_val = next;
                    value_changed = true;
                }
                break;
            }
            // 按钮：只触发点击回调，不改变值
            // Button: fires click callbacks only, value unchanged
            case CRIMSON_CONTROL_BUTTON:
                trigger_button = true;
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
            if (!mod.managed_tabs.contains(tab_key)) mod.has_unsaved_changes = true;
            ++m_revision;
        }
        updated = item.current_value;
    }

    if (out_new_value) *out_new_value = updated;

    // delta==0 表示确认/激活，额外触发一次激活事件
    // delta==0 means confirm/activate, so also fire the activated event
    if (delta_direction == 0) {
        NotifyItemActivated(mod_index, tab_index, section_index, item_index);
    }
    // 触发按钮：先 Mod 自身的 on_button_clicked，再注册中心登记的回调
    // Fire button: the mod's own on_button_clicked first, then the registry-registered handler
    if (trigger_button) {
        if (btn_fn) InvokeModCallback(mod_id, "on_button_clicked", SafeInvokeButtonClicked, btn_fn, tab_key.c_str(), item_key.c_str(), user_data);
        if (btn_handler.fn) InvokeModCallback(mod_id, "item.on_button", SafeInvokeButtonHandler, btn_handler.fn, mod_id.c_str(), item_key.c_str(), btn_handler.user_data);
    }
    if (value_changed && changed_fn) {
        CrimsonSettingValue c_val = updated.ToC();
        InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    // 纯按钮控件没有值变化，也要以 NONE 类型通知一次 on_setting_changed
    // A pure button control has no value change, but still notifies on_setting_changed once with a NONE-typed value
    } else if (ctrlType == CRIMSON_CONTROL_BUTTON && changed_fn) {
        CrimsonSettingValue c_val{};
        c_val.type = CRIMSON_VALUE_NONE;
        InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

// 设置文本类条目的值（截断到 max_length 并校验绑定兼容性），然后在锁外回调 Mod
// Set a text item's value (truncated to max_length, binding-compatibility checked), then notify the mod outside the lock
bool ModRegistry::SetItemTextValue(std::size_t mod_index,
                                  std::size_t tab_index,
                                  std::size_t section_index,
                                  std::size_t item_index,
                                  const std::string& new_text) {
    std::string mod_id;
    std::string tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        mod_id = mod.mod_id;
        if (tab_index >= mod.tabs.size()) return false;
        auto& tab = mod.tabs[tab_index];
        tab_key = tab.key;
        if (section_index >= tab.sections.size()) return false;
        auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;

        auto& item = sec.items[item_index];
        if (item.read_only) return false;
        // 绑定类控件要校验键盘/手柄兼容性
        // Binding controls validate keyboard/gamepad compatibility
        if (!AllowedBinding(mod,tab.key,item,new_text)) return false;
        if (item.control_type == CRIMSON_CONTROL_FONT) {
            OwnedSettingValue candidate{};
            candidate.type = CRIMSON_VALUE_STRING; candidate.str_val = new_text;
            if (!ValidValue(item, candidate)) return false;
        }
        // 文件路径超长时拒绝提交，不得静默截断或切开 UTF-8 文件名。
        // Reject overlong file paths instead of silently truncating them or splitting a UTF-8 filename.
        if (item.control_type == CRIMSON_CONTROL_FILE_PATH && new_text.size() > item.max_length) return false;
        // 写入字符串值并按 max_length 截断
        // Store the string value, truncated to max_length
        RememberRestartBaseline(mod, tab_key, item);
        item.current_value.type = CRIMSON_VALUE_STRING;
        item.current_value.str_val = new_text.substr(0, item.max_length);
        if (!mod.managed_tabs.contains(tab_key)) mod.has_unsaved_changes = true;
        ++m_revision;
        updated = item.current_value;
        item_key = item.key;
        fn = mod.on_setting_changed;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
    }
    if (fn) {
        CrimsonSettingValue c_val = updated.ToC();
        InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

// 恢复默认值：优先调用 Mod 的 reset_defaults；没有该回调时逐条回退并走 on_setting_changed 兜底
// Reset to defaults: prefer the mod's reset_defaults; without it, fall back per item and notify via on_setting_changed
bool ModRegistry::ResetToDefaults(std::size_t mod_index, int tab_index) {
    std::string mod_id;
    CrimsonModResetDefaultsFn reset_fn = nullptr;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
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

        reset_fn = mod.reset_defaults;
        changed_fn = mod.on_setting_changed;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;

        // tab_index >= 0 时只重置指定页签；主页页签没有可重置的设置项
        // When tab_index >= 0 only that tab is reset; the homepage tab has no resettable settings
        if (tab_index >= 0) {
            if (static_cast<std::size_t>(tab_index) >= mod.tabs.size()) return false;
            if (mod.tabs[tab_index].is_homepage) return false;
            tab_key = mod.tabs[tab_index].key;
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
                    mod.has_unsaved_changes = true;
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
                InvokeModCallback(mod_id, "reset_defaults", SafeInvokeResetDefaults, reset_fn, key.c_str(), user_data);
        } else InvokeModCallback(mod_id, "reset_defaults", SafeInvokeResetDefaults, reset_fn, has_tab_key ? tab_key.c_str() : nullptr, user_data);
    } else if (changed_fn) {
        for (const auto& ch : fallback_changes) {
            CrimsonSettingValue c_val = ch.val.ToC();
            InvokeModCallback(mod_id, "on_setting_changed", SafeInvokeChanged, changed_fn, ch.tab_key.c_str(), ch.key.c_str(), &c_val, user_data);
        }
    }
    return true;
}

// 保存 Mod：通过 on_save_config 批量导出全量配置条目快照
// Save the mod: bulk-export full config entry snapshots via on_save_config
bool ModRegistry::SaveMod(std::size_t mod_index, const char* expected_mod) {
    std::string mod_id;
    std::string mod_name;
    CrimsonModSaveConfigFn save_cfg_fn = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;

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

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        mod_id = mod.mod_id;
        save_cfg_fn = mod.on_save_config;
        if (expected_mod && mod_id != expected_mod) return false;
        // 启用宿主托管保存时 on_save_config 可以为空。
        // With host-managed saving, on_save_config may be null.
        persist = ModPersistenceStore::Instance().IsEnabled(mod_id);
        if (!save_cfg_fn && !persist) return false;
        cleared_tabs.assign(mod.persist_reset_tabs.begin(), mod.persist_reset_tabs.end());
        mod_name = mod.mod_name.empty() ? mod.fallback_name : mod.mod_name;
        if (mod_name.empty()) mod_name = mod_id;
        user_data = mod.user_data;
        callbackModule = mod.callbackModule;
        // 先清除已有修改标记，保留回调中产生的新修改；失败时恢复标记。
        // Clear previous edits while preserving edits made inside the callback; restore the flag on failure.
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
    if (save_cfg_fn) {
        completed = InvokeModCallback(mod_id, "on_save_config", SafeInvokeSaveConfig, save_cfg_fn,
            c_entries.empty() ? nullptr : c_entries.data(), static_cast<std::uint32_t>(c_entries.size()), user_data) && completed;
    }
    std::shared_ptr<DialogRequest> notice;
    if (completed && requires_restart) {
        notice = std::make_shared<DialogRequest>();
        notice->mod_id = mod_id;
        notice->restart_notice = true;
        notice->title = I18nManager::Instance().GetText("cmm_restart_title", "Restart Required");
        notice->message = mod_name + "\n\n" + I18nManager::Instance().GetText("cmm_restart_saved",
            "Settings saved. Some changes will take effect after restarting the game.");
        notice->yes_text = I18nManager::Instance().GetText("cmm_key_close", "Close");
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& mod : m_mods) if (mod.mod_id == mod_id &&
            !mod.callbackModule.owner_before(callbackModule) && !callbackModule.owner_before(mod.callbackModule)) {
            if (persisted) for (const auto& tab : cleared_tabs) mod.persist_reset_tabs.erase(tab);
            if (!completed) {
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
                // 每个模组最多排队一条重启通知，关闭菜单后的保存也能显示。
                // Queue at most one restart notice per mod, including saves as the menu closes.
                if (notice && m_next_dialog && std::none_of(m_dialogs.begin(), m_dialogs.end(), [&](const auto& dialog) {
                    return dialog->restart_notice && dialog->mod_id == mod_id;
                })) {
                    notice->handle = m_next_dialog++;
                    m_dialogs.push_back(std::move(notice));
                }
            }
            ++m_revision;
            break;
        }
    }
    return completed;
}

// 丢弃未保存的修改：清空非主页页签内容，下次访问时重新加载
// Discard unsaved changes: clear non-homepage tab content so it reloads next time
bool ModRegistry::DiscardModChanges(std::size_t mod_index) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    auto& mod = m_mods[mod_index];
    mod.has_unsaved_changes = false;
    mod.restart_baselines.clear();
    // 重新加载时再次套用已保存的值。
    // Reapply the saved values when the tabs reload.
    mod.persist_applied_tabs.clear();
    mod.persist_reset_tabs.clear();
    ++m_revision;
    for (auto& tab : mod.tabs) {
        if (!tab.is_homepage && !mod.managed_tabs.contains(tab.key)) {
            tab.content_loaded = false;
            tab.sections.clear();
        }
    }
    ++m_revision;
    return true;
}

// 查询指定 Mod 当前是否有未保存的修改
// Query whether the given mod has unsaved changes
bool ModRegistry::HasUnsavedChanges(std::size_t mod_index) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    return m_mods[mod_index].has_unsaved_changes;
}

// 使指定 Mod 的页签列表失效，下次访问时重新向 Mod 拉取
// Invalidate the mod's tab list so it is re-fetched from the mod next time
bool ModRegistry::UpdateTabs(const std::string& mod_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id == mod_id) {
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
    std::unique_lock<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (tab.key == tab_key) {
                if (new_content) {
                    for (auto& section : parsed)
                        for (auto& item : section.items) ApplyTableCellStyles(mod, tab_key, item);
                    // 页签首次经此路径获得内容时同样套用存储值。
                    // Stored values also apply when a tab first receives content through this path.
                    ApplyStoredValues(mod, tab_key, parsed, stored.get(), changes);
                    changed_fn = mod.on_setting_changed;
                    user_data = mod.user_data;
                    callbackModule = mod.callbackModule;
                    tab.sections = std::move(parsed);
                    tab.content_loaded = true;
                    tab.loaded_lang_code = I18nManager::Instance().GetActiveLanguage();
                } else {
                    tab.content_loaded = false;
                    tab.sections.clear();
                }
                ++m_revision;
                lock.unlock();
                NotifyStoredChanges(mod_id, changed_fn, user_data, changes);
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
    CrimsonModCustomRowEnterFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_enter; ud = m.user_data; callbackModule = m.callbackModule; break; }
        }
    }
    if (fn) InvokeModCallback(mod_id, "on_custom_row_enter", SafeInvokeCustomRowEnter, fn, tab_key.c_str(), item_key.c_str(), ud);
}

// 通知 Mod 指针离开了某个自绘行
// Notify the mod that the pointer left a custom row
void ModRegistry::NotifyCustomRowExit(const std::string& mod_id, const std::string& tab_key, const std::string& item_key) {
    std::shared_ptr<void> callbackModule;
    CrimsonModCustomRowExitFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_exit; ud = m.user_data; callbackModule = m.callbackModule; break; }
        }
    }
    if (fn) InvokeModCallback(mod_id, "on_custom_row_exit", SafeInvokeCustomRowExit, fn, tab_key.c_str(), item_key.c_str(), ud);
}

// 请求 Mod 绘制某个自绘行
// Ask the mod to render a custom row
void ModRegistry::RenderCustomRow(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomRenderContext& ctx) {
    std::shared_ptr<void> callbackModule;
    CrimsonModCustomRowRenderFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_render; ud = m.user_data; callbackModule = m.callbackModule; break; }
        }
    }
    if (fn) InvokeModCallback(mod_id, "on_custom_row_render", SafeInvokeCustomRowRender, fn, tab_key.c_str(), item_key.c_str(), &ctx, ud);
}

// 把输入事件分发给自绘行，返回事件是否被消费
// Dispatch an input event to the custom row; returns whether the event was consumed
bool ModRegistry::DispatchCustomRowInput(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomInputEvent& ev) {
    std::shared_ptr<void> callbackModule;
    CrimsonModCustomRowInputFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_input; ud = m.user_data; callbackModule = m.callbackModule; break; }
        }
    }
    return fn ? (InvokeModCallback(mod_id, "on_custom_row_input", SafeInvokeCustomRowInput, fn, tab_key.c_str(), item_key.c_str(), &ev, ud) != 0) : false;
}

// 打开第三层自定义页面；若已有页面处于激活状态，先触发其 on_exit
// Open a third-level custom page; if another page is active, fire its on_exit first
bool ModRegistry::OpenCustomPage(const std::string& mod_id, const std::string& page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data) {
    if (mod_id.empty() || page_id.empty() || !callbacks) return false;
    ActiveCustomPage prev;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        bool mod_exists = false;
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { mod_exists = true; break; }
        }
        if (!mod_exists) return false;
        prev = m_custom_page;
        if (prev.entered && m_custom_page_thread != GetCurrentThreadId()) {
            m_pending_page_exits.push_back(prev);
            prev = {};
        }
        m_custom_page.active = true;
        m_custom_page.mod_id = mod_id;
        m_custom_page.page_id = page_id;
        m_custom_page.callbacks = *callbacks;
        m_custom_page.callbackModule = RetainCallbackModule(callbacks->on_render);
        m_custom_page.user_data = user_data;
        m_custom_page.entered = false;
        ++m_revision;
    }
    // 旧页面已进入过，切换前先回调它的 on_exit
    // The previous page was entered, so fire its on_exit before switching
    if (prev.active && prev.entered && prev.callbacks.on_exit) {
        InvokeModCallback(prev.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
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
        if (prev.entered && m_custom_page_thread != GetCurrentThreadId()) {
            m_pending_page_exits.push_back(prev);
            prev = {};
        }
        m_custom_page = {};
        ++m_revision;
    }
    if (prev.entered && prev.callbacks.on_exit) {
        InvokeModCallback(prev.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    return true;
}

// 获取当前激活的自定义页面副本
// Get a copy of the currently active custom page
ActiveCustomPage ModRegistry::GetActiveCustomPage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_custom_page;
}

// 保证自定义页面的 on_enter 只触发一次
// Ensure the custom page's on_enter fires exactly once
void ModRegistry::EnsureCustomPageEntered() {
    // 后台请求只改变页面状态；退出与进入回调在渲染线程依次执行。
    // Background requests only change page state; exit and enter callbacks run sequentially on the render thread.
    std::vector<ActiveCustomPage> exits;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_custom_page_thread = GetCurrentThreadId();
        exits.swap(m_pending_page_exits);
    }
    for (const auto& page : exits) {
        if (page.callbacks.on_exit) InvokeModCallback(page.mod_id, "custom_page.on_exit", SafeInvokeCustomPageExit, page.callbacks.on_exit, page.page_id.c_str(), page.user_data);
    }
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
        InvokeModCallback(cp.mod_id, "custom_page.on_enter", SafeInvokeCustomPageEnter, cp.callbacks.on_enter, cp.page_id.c_str(), cp.user_data);
    }
}

// 渲染当前自定义页面（先确保已进入）
// Render the active custom page (ensuring it has been entered first)
void ModRegistry::RenderCustomPage(const CrimsonCustomRenderContext& ctx) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (cp.active && cp.callbacks.on_render) {
        InvokeModCallback(cp.mod_id, "custom_page.on_render", SafeInvokeCustomPageRender, cp.callbacks.on_render, cp.page_id.c_str(), &ctx, cp.user_data);
    }
}

// 把输入事件分发给当前自定义页面，返回事件是否被消费
// Dispatch an input event to the active custom page; returns whether it was consumed
bool ModRegistry::DispatchCustomPageInput(const CrimsonCustomInputEvent& ev) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (!cp.active || !cp.callbacks.on_input) return false;
    return InvokeModCallback(cp.mod_id, "custom_page.on_input", SafeInvokeCustomPageInput, cp.callbacks.on_input, cp.page_id.c_str(), &ev, cp.user_data) != 0;
}

// 更新屏幕上可见条目的快照（菜单打开期间由 UI 布局写入）
// Update the on-screen visible-items snapshot (written by the UI layout while the menu is open)
void ModRegistry::UpdateVisibleItemsSnapshot(const std::string& mod_id, std::vector<VisibleItemRecord> items) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_mod_id = mod_id;
    m_visible_items = std::move(items);
}

// 清空可见条目快照（菜单关闭时调用）
// Clear the visible-items snapshot (called when the menu closes)
void ModRegistry::ClearVisibleItemsSnapshot() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_mod_id.clear();
    m_visible_items.clear();
}

// 把可见条目快照导出为 C 数组（最多 max_count 条），并通过 out_total_count 输出总数
// Export the visible-items snapshot as a C array (up to max_count entries) and report the total via out_total_count
bool ModRegistry::GetVisibleItems(const std::string& mod_id, CrimsonVisibleItemInfo* out_items, std::uint32_t max_count, std::uint32_t* out_total_count) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 其它 Mod 或空快照直接返回总数 0
    // A different mod or an empty snapshot just reports a total of 0
    if (m_visible_mod_id != mod_id || m_visible_items.empty()) {
        if (out_total_count) *out_total_count = 0;
        return true;
    }
    if (out_total_count) *out_total_count = static_cast<std::uint32_t>(m_visible_items.size());
    if (out_items && max_count > 0) {
        // 拷贝到调用方缓冲区；字符串指针指向内部存储，调用期间有效
        // Copy into the caller's buffer; the string pointers refer to internal storage and stay valid during the call
        const std::size_t n = std::min<std::size_t>(max_count, m_visible_items.size());
        for (std::size_t i = 0; i < n; ++i) {
            out_items[i].tab_key = m_visible_items[i].tab_key.c_str();
            out_items[i].item_key = m_visible_items[i].item_key.c_str();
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
        if (m.mod_id != "CDModMenu") continue;
        for (auto& t : m.tabs) {
            if (t.key == "Overlays") {
                t.content_loaded = false;
                break;
            }
        }
        break;
    }
}

// 按字段掩码原子配置，启用状态无需先注册再单独关闭。
// Configure atomically by field mask so initial enablement needs no separate follow-up call.
bool ModRegistry::SetOverlayLayer(const std::string& mod_id, const std::string& layer_id, const CrimsonOverlayLayer* layer) {
    if (mod_id.empty() || layer_id.empty()) return false;
    if (!layer) return UnregisterOverlayLayer(mod_id, layer_id);
    if (!layer->fields || (layer->fields & ~CRIMSON_OVERLAY_ALL) ||
        ((layer->fields & CRIMSON_OVERLAY_CONTENT) && !layer->on_render)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; })) return false;
    auto it = std::find_if(m_overlay_layers.begin(), m_overlay_layers.end(), [&](const auto& l) { return l.mod_id == mod_id && l.layer_id == layer_id; });
    if (it == m_overlay_layers.end()) {
        if (!(layer->fields & CRIMSON_OVERLAY_CONTENT)) return false;
        m_overlay_layers.push_back({mod_id, layer_id, layer_id, 0, true, nullptr, nullptr});
        it = std::prev(m_overlay_layers.end());
    }
    if (layer->fields & CRIMSON_OVERLAY_CONTENT) {
        it->display_name = layer->display_name ? layer->display_name : layer_id;
        it->callbackModule = RetainCallbackModule(layer->on_render);
        it->render_fn = layer->on_render;
        it->user_data = layer->user_data;
    }
    if (layer->fields & CRIMSON_OVERLAY_ORDER) it->z_order = layer->z_order;
    if (layer->fields & CRIMSON_OVERLAY_ENABLED) it->enabled = layer->enabled != 0;
    InvalidateHostOverlaysTabLocked();
    ++m_revision;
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
    // 缺少关键参数（mod_id/layer_id 为空或无渲染回调）直接拒绝
    // Reject when key parameters are missing (empty ids or no render callback)
    if (mod_id.empty() || layer_id.empty() || !render_fn) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    // 已存在则原地更新
    // Update in place when the layer already exists
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.display_name = display_name.empty() ? layer_id : display_name;
            l.z_order = z_order;
            l.render_fn = render_fn;
            l.callbackModule = RetainCallbackModule(render_fn);
            l.user_data = user_data;
            InvalidateHostOverlaysTabLocked();
            ++m_revision;
            return true;
        }
    }
    m_overlay_layers.push_back({
        mod_id,
        layer_id,
        display_name.empty() ? layer_id : display_name,
        z_order,
        true,
        render_fn,
        user_data,
        RetainCallbackModule(render_fn)
    });
    InvalidateHostOverlaysTabLocked();
    ++m_revision;
    return true;
}

// 注销指定的叠加层
// Unregister the given overlay layer
bool ModRegistry::UnregisterOverlayLayer(const std::string& mod_id, const std::string& layer_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto prev = m_overlay_layers.size();
    std::erase_if(m_overlay_layers, [&](const RegisteredOverlayLayer& l) {
        return l.mod_id == mod_id && l.layer_id == layer_id;
    });
    if (m_overlay_layers.size() != prev) {
        InvalidateHostOverlaysTabLocked();
        ++m_revision;
        return true;
    }
    return false;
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
bool ModRegistry::HasEnabledOverlayLayers() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& l : m_overlay_layers) {
        if (l.enabled && l.render_fn) return true;
    }
    return false;
}

// 按 z_order 依次渲染所有已启用的叠加层
// Render all enabled overlay layers in z_order
void ModRegistry::RenderOverlayLayers(const CrimsonOverlayRenderContext& ctx) {
    const auto layers = GetOverlayLayersSnapshot();
    for (const auto& l : layers) {
        // 跳过禁用或没有渲染回调的层
        // Skip disabled layers or layers without a render callback
        if (l.enabled && l.render_fn) {
            InvokeModCallback(l.mod_id, "overlay.on_render", SafeInvokeOverlayRender, l.render_fn, l.layer_id.c_str(), &ctx, l.user_data);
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
            if (item.is_integer || item.current_value.type == CRIMSON_VALUE_INT) {
                const char* fmt = item.value_format.empty() ? "%d" : item.value_format.c_str();
                std::snprintf(buf, sizeof(buf), fmt, item.current_value.int_val);
            } else {
                const char* fmt = item.value_format.empty() ? "%.2f" : item.value_format.c_str();
                std::snprintf(buf, sizeof(buf), fmt, item.current_value.float_val);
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
