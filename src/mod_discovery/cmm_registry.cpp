#include "cmm_control_values.h"
#include "cmm_registry.h"
#include "crimson_mod_menu.hpp"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"
#include "../overlay/cmm_overlay.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>

namespace cmm {
namespace {

std::string SafeStr(const char* s) {
    return s ? std::string(s) : std::string();
}

bool ValidControlType(CrimsonControlType t) noexcept {
    return t >= CRIMSON_CONTROL_TOGGLE && t <= CRIMSON_CONTROL_GAMEPAD_BIND;
}

bool IsCompatibleBindingValue(CrimsonControlType type, const std::string& val) {
    if (type != CRIMSON_CONTROL_KEYBIND && type != CRIMSON_CONTROL_GAMEPAD_BIND) return true;
    if (val.empty()) return true;
    crimson::Binding b{};
    if (!crimson::ParseBinding(val, b)) return false;
    return (type == CRIMSON_CONTROL_GAMEPAD_BIND) ? b.gamepad : !b.gamepad;
}

int SafeInvokeGetInfo(CrimsonModGetInfoFn fn, const char* lang, CrimsonModInfo* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int SafeInvokeGetHomepage(CrimsonModGetHomepageFn fn, const char* lang, CrimsonModHomepage* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int SafeInvokeGetTabs(CrimsonModGetTabsFn fn, const char* lang, CrimsonModTabList* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int SafeInvokeGetTabContent(CrimsonModGetTabContentFn fn, const char* tab, const char* lang, CrimsonModTabContent* out, void* ud) noexcept {
    if (!fn) return 0;
    __try { return fn(tab, lang, out, ud); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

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

void SafeInvokeResetDefaults(CrimsonModResetDefaultsFn fn, const char* tab_key, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(tab_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod reset_defaults raised an exception");
    }
}

void SafeInvokeSaveSettings(CrimsonModSaveSettingsFn fn, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod save_settings raised an exception");
    }
}

void SafeInvokeSaveConfig(CrimsonModSaveConfigFn fn, const CrimsonModConfigEntry* entries, std::uint32_t count, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(entries, count, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_save_config raised an exception");
    }
}

void SafeInvokeCustomRowEnter(CrimsonModCustomRowEnterFn fn, const char* tab_key, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_enter raised an exception for %s/%s", tab_key, item_key);
    }
}

void SafeInvokeCustomRowExit(CrimsonModCustomRowExitFn fn, const char* tab_key, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_exit raised an exception for %s/%s", tab_key, item_key);
    }
}

void SafeInvokeCustomRowRender(CrimsonModCustomRowRenderFn fn, const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(tab_key, item_key, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_render raised an exception for %s/%s", tab_key, item_key);
    }
}

int SafeInvokeCustomRowInput(CrimsonModCustomRowInputFn fn, const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* ev, void* user_data) noexcept {
    if (!fn) return 0;
    __try { return fn(tab_key, item_key, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod on_custom_row_input raised an exception for %s/%s", tab_key, item_key);
        return 0;
    }
}

void SafeInvokeCustomPageEnter(void (*fn)(const char*, void*), const char* page_id, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_enter raised an exception for %s", page_id);
    }
}

void SafeInvokeCustomPageRender(void (*fn)(const char*, const CrimsonCustomRenderContext*, void*), const char* page_id, const CrimsonCustomRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_render raised an exception for %s", page_id);
    }
}

int SafeInvokeCustomPageInput(int (*fn)(const char*, const CrimsonCustomInputEvent*, void*), const char* page_id, const CrimsonCustomInputEvent* ev, void* user_data) noexcept {
    if (!fn) return 0;
    __try { return fn(page_id, ev, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_input raised an exception for %s", page_id);
        return 0;
    }
}

void SafeInvokeCustomPageExit(void (*fn)(const char*, void*), const char* page_id, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(page_id, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod custom page on_exit raised an exception for %s", page_id);
    }
}

void SafeInvokeOverlayRender(CrimsonModOverlayRenderFn fn, const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data) noexcept {
    if (!fn) return;
    __try { fn(layer_id, ctx, user_data); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Mod overlay render_fn raised an exception for %s", layer_id);
    }
}

void SafeInvokeButtonHandler(CrimsonModButtonCallbackFn fn, const char* mod_id, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(mod_id, item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Registered button handler raised an exception for %s/%s", mod_id, item_key);
    }
}

void SafeInvokeActivatedHandler(CrimsonModItemActivatedFn fn, const char* mod_id, const char* tab_key, const char* item_key, void* user_data) noexcept {
    if (!fn) return;
    __try {
        fn(mod_id, tab_key ? tab_key : "", item_key, user_data);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("Registered item activated handler raised an exception for %s/%s", mod_id, item_key);
    }
}

bool ParseSections(const CrimsonModTabContent& content, std::vector<RegisteredSection>& out_sections) {
    out_sections.clear();
    if (content.section_count > 0 && !content.sections) return false;
    size_t rows = 0;
    std::set<std::string> keys;

    for (std::uint32_t s = 0; s < content.section_count; ++s) {
        const auto& c_sec = content.sections[s];
        RegisteredSection sec;
        sec.key = c_sec.key ? c_sec.key : std::format("sec_{}", s);
        sec.title = SafeStr(c_sec.title);

        if (c_sec.item_count > 0 && !c_sec.items) return false;
        for (std::uint32_t i = 0; i < c_sec.item_count; ++i) {
            const auto& c_item = c_sec.items[i];
            if (!c_item.key || c_item.key[0] == '\0') continue;

            RegisteredItem item;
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
            item.step = (c_item.constraints.step > 0.0f) ? c_item.constraints.step : 1.0f;
            item.is_integer = (c_item.constraints.is_integer != 0);
            item.value_format = SafeStr(c_item.constraints.value_format);
            if (c_item.constraints.option_count > 256) return false;
            if (c_item.constraints.options && c_item.constraints.option_count > 0) {
                for (std::uint32_t o = 0; o < c_item.constraints.option_count; ++o) {
                    item.options.push_back(SafeStr(c_item.constraints.options[o]));
                }
            }
            const std::uint32_t defMaxLen = (item.control_type == CRIMSON_CONTROL_MULTILINE_TEXT) ? 1024u : 64u;
            item.max_length = c_item.constraints.max_length ? std::min(c_item.constraints.max_length, 4094u) : defMaxLen;
            item.placeholder = SafeStr(c_item.constraints.placeholder);
            item.button_text = SafeStr(c_item.constraints.button_text);
            item.custom_height = (c_item.constraints.custom_height > 0.0f)
                                     ? std::clamp(c_item.constraints.custom_height, 24.0f, 600.0f)
                                     : 64.0f;
            item.read_only = (c_item.read_only != 0);
            item.hidden = (c_item.hidden != 0);

            if (++rows > 512 || !SafeIniName(item.key) || !keys.insert(item.key).second ||
                !ValidControlType(item.control_type)) {
                return false;
            }
            if (!SafeFormat(item.value_format, item.is_integer)) item.value_format.clear();
            sec.items.push_back(std::move(item));
        }
        out_sections.push_back(std::move(sec));
    }
    return true;
}

std::string LocalizedHomepageTabTitle(const std::string& lang_code) {
    return I18nManager::Instance().GetTextForLanguage(lang_code, "cmm_tab_home", "Home");
}

} // namespace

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

ModRegistry& ModRegistry::Instance() {
    static ModRegistry s_instance;
    return s_instance;
}

void ModRegistry::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_mods.clear();
    ++m_revision;
}

bool ModRegistry::RegisterMod(const CrimsonModRegistration* reg) {
    if (!reg) return false;
    if (reg->abi_version != CRIMSON_MOD_SETTINGS_ABI_VERSION) {
        LogWarn("Skipping mod registration due to ABI mismatch (expected %u, got %u)",
                CRIMSON_MOD_SETTINGS_ABI_VERSION, reg->abi_version);
        return false;
    }
    if (!reg->mod_id || !SafeModId(reg->mod_id)) {
        LogWarn("Skipping mod registration because mod_id is invalid or empty");
        return false;
    }

    RegisteredMod mod;
    mod.mod_id = reg->mod_id;
    mod.fallback_name = SafeStr(reg->fallback_name ? reg->fallback_name : reg->mod_id);
    mod.mod_name = mod.fallback_name;
    mod.mod_version = SafeStr(reg->mod_version);
    mod.mod_author = SafeStr(reg->mod_author);
    mod.has_homepage = (reg->has_homepage != 0);
    mod.user_data = reg->user_data;
    mod.get_mod_info = reg->get_mod_info;
    mod.get_tabs = reg->get_tabs;
    mod.get_tab_content = reg->get_tab_content;
    mod.get_homepage = reg->get_homepage;
    mod.on_setting_changed = reg->on_setting_changed;
    mod.on_item_activated = reg->on_item_activated;
    mod.on_button_clicked = reg->on_button_clicked;
    mod.reset_defaults = reg->reset_defaults;
    mod.save_settings = reg->save_settings;
    mod.on_save_config = reg->on_save_config;
    mod.on_custom_row_enter = reg->on_custom_row_enter;
    mod.on_custom_row_exit = reg->on_custom_row_exit;
    mod.on_custom_row_render = reg->on_custom_row_render;
    mod.on_custom_row_input = reg->on_custom_row_input;

    std::lock_guard<std::mutex> lock(m_mutex);
    bool replaced = false;
    for (auto& existing : m_mods) {
        if (existing.mod_id == mod.mod_id) {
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

bool ModRegistry::UnregisterMod(const std::string& mod_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto prev = m_mods.size();
    std::erase_if(m_mods, [&](const RegisteredMod& m) { return m.mod_id == mod_id; });
    std::erase_if(m_overlay_layers, [&](const RegisteredOverlayLayer& l) { return l.mod_id == mod_id; });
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

void ModRegistry::EnsureModListInfoLoaded(const std::string& lang_code) {
    struct Pending {
        std::string mod_id;
        CrimsonModGetInfoFn fn = nullptr;
        void* user_data = nullptr;
    };
    std::vector<Pending> todo;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (!m.info_loaded || m.info_lang_code != lang_code) {
                if (m.get_mod_info) {
                    todo.push_back({ m.mod_id, m.get_mod_info, m.user_data });
                }
            }
        }
    }

    for (const auto& p : todo) {
        CrimsonModInfo info{};
        if (SafeInvokeGetInfo(p.fn, lang_code.c_str(), &info, p.user_data)) {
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

void ModRegistry::EnsureModTabsLoaded(std::size_t mod_index, const std::string& lang_code) {
    std::string mod_id;
    bool has_homepage = false;
    CrimsonModGetTabsFn fn = nullptr;
    CrimsonModGetHomepageFn home_fn = nullptr;
    void* user_data = nullptr;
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
        need_tabs = (!m.tabs_loaded || m.tabs_lang_code != lang_code);
        need_home = has_homepage && home_fn && (!m.homepage.loaded || m.homepage.loaded_lang_code != lang_code);
    }

    if (!need_tabs && !need_home) return;

    RegisteredHomepage hp{};
    bool hp_ok = false;
    if (need_home && home_fn) {
        CrimsonModHomepage c_hp{};
        if (SafeInvokeGetHomepage(home_fn, lang_code.c_str(), &c_hp, user_data)) {
            hp.loaded = true;
            hp.loaded_lang_code = lang_code;
            hp.title = SafeStr(c_hp.title);
            hp.summary = SafeStr(c_hp.summary);
            hp.author = SafeStr(c_hp.author);
            hp.version = SafeStr(c_hp.version);
            hp_ok = true;
        }
    }

    std::vector<RegisteredTab> new_tabs;
    bool tabs_ok = false;
    if (need_tabs) {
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
            if (SafeInvokeGetTabs(fn, lang_code.c_str(), &c_list, user_data) && c_list.tab_count > 0 && c_list.tabs) {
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

void ModRegistry::EnsureTabContentLoaded(std::size_t mod_index, std::size_t tab_index, const std::string& lang_code) {
    std::string mod_id;
    std::string tab_key;
    CrimsonModGetTabContentFn fn = nullptr;
    void* user_data = nullptr;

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
    }

    CrimsonModTabContent c_content{};
    if (!SafeInvokeGetTabContent(fn, tab_key.c_str(), lang_code.c_str(), &c_content, user_data)) return;

    std::vector<RegisteredSection> parsed;
    if (!ParseSections(c_content, parsed)) {
        LogWarn("Invalid tab content returned for %s/%s", mod_id.c_str(), tab_key.c_str());
        return;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        for (auto& t : m.tabs) {
            if (t.key == tab_key) {
                t.sections = std::move(parsed);
                t.content_loaded = true;
                t.loaded_lang_code = lang_code;
                ++m_revision;
                return;
            }
        }
    }
}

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

void ModRegistry::RefreshModList() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        m.info_loaded = false;
    }
    ++m_revision;
}

bool ModRegistry::SetItemTitle(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const std::string& new_title) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        for (auto& t : m.tabs) {
            if (!tab_key.empty() && t.key != tab_key) continue;
            for (auto& s : t.sections) {
                for (auto& item : s.items) {
                    if (item.key == item_key) {
                        item.title = new_title;
                        ++m_revision;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool ModRegistry::SetItemDescription(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const std::string& new_desc) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        for (auto& t : m.tabs) {
            if (!tab_key.empty() && t.key != tab_key) continue;
            for (auto& s : t.sections) {
                for (auto& item : s.items) {
                    if (item.key == item_key) {
                        item.description = new_desc;
                        ++m_revision;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool ModRegistry::SetItemValue(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const OwnedSettingValue& new_value) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id != mod_id) continue;
        for (auto& t : m.tabs) {
            if (!tab_key.empty() && t.key != tab_key) continue;
            for (auto& s : t.sections) {
                for (auto& item : s.items) {
                    if (item.key == item_key) {
                        if (!ValidValue(item, new_value)) return false;
                        item.current_value = new_value;
                        ++m_revision;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

bool ModRegistry::RegisterButtonHandler(const std::string& mod_id, const std::string& item_key, CrimsonModButtonCallbackFn fn, void* user_data) {
    if (mod_id.empty() || item_key.empty()) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id == mod_id) {
            if (fn) m.button_handlers[item_key] = { fn, user_data };
            else m.button_handlers.erase(item_key);
            return true;
        }
    }
    return false;
}

bool ModRegistry::RegisterItemActivatedHandler(const std::string& mod_id, const std::string& item_key, CrimsonModItemActivatedFn fn, void* user_data) {
    if (mod_id.empty() || item_key.empty()) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& m : m_mods) {
        if (m.mod_id == mod_id) {
            if (fn) m.activated_handlers[item_key] = { fn, user_data };
            else m.activated_handlers.erase(item_key);
            return true;
        }
    }
    return false;
}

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

bool ModRegistry::ApplySettingChange(const std::string& mod_id,
                                     const std::string& tab_key,
                                     const std::string& item_key,
                                     const OwnedSettingValue& new_value) {
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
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
                            if (item.read_only || !ValidValue(item, new_value)) return false;
                            item.current_value = new_value;
                            mod.has_unsaved_changes = true;
                            fn = mod.on_setting_changed;
                            user_data = mod.user_data;
                            resolved_tab = tab.key;
                            goto found;
                        }
                    }
                }
            }
        }
        return false;
    }
found:
    if (fn) {
        CrimsonSettingValue c_val = new_value.ToC();
        SafeInvokeChanged(fn, resolved_tab.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

bool ModRegistry::NotifyItemActivated(std::size_t mod_index,
                                      std::size_t tab_index,
                                      std::size_t section_index,
                                      std::size_t item_index) {
    std::string mod_id, tab_key, item_key;
    CrimsonModOnItemActivatedFn act_fn = nullptr;
    ItemActivatedHandler item_act{};
    void* user_data = nullptr;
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
        if (auto it = mod.activated_handlers.find(item_key); it != mod.activated_handlers.end()) {
            item_act = it->second;
        }
    }
    if (act_fn) SafeInvokeItemActivated(act_fn, tab_key.c_str(), item_key.c_str(), user_data);
    if (item_act.fn) SafeInvokeActivatedHandler(item_act.fn, mod_id.c_str(), tab_key.c_str(), item_key.c_str(), item_act.user_data);
    return true;
}

bool ModRegistry::InteractWithItem(std::size_t mod_index,
                                   std::size_t tab_index,
                                   std::size_t section_index,
                                   std::size_t item_index,
                                   int delta_direction,
                                   OwnedSettingValue* out_new_value) {
    std::string mod_id, tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonControlType ctrlType = CRIMSON_CONTROL_TOGGLE;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    CrimsonModOnButtonClickedFn btn_fn = nullptr;
    ButtonHandler btn_handler{};
    void* user_data = nullptr;
    bool value_changed = false;
    bool trigger_button = false;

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
        if (item.read_only || item.control_type == CRIMSON_CONTROL_LONG_TEXT) return false;

        item_key = item.key;
        ctrlType = item.control_type;
        changed_fn = mod.on_setting_changed;
        btn_fn = mod.on_button_clicked;
        user_data = mod.user_data;
        if (auto it = mod.button_handlers.find(item_key); it != mod.button_handlers.end()) {
            btn_handler = it->second;
        }

        switch (item.control_type) {
            case CRIMSON_CONTROL_TOGGLE: {
                item.current_value.type = CRIMSON_VALUE_BOOL;
                item.current_value.bool_val = !item.current_value.bool_val;
                value_changed = true;
                break;
            }
            case CRIMSON_CONTROL_SLIDER:
            case CRIMSON_CONTROL_NUMBER: {
                int dir = (delta_direction == 0) ? 1 : (delta_direction > 0 ? 1 : -1);
                float cur = item.is_integer
                    ? static_cast<float>(item.current_value.int_val)
                    : item.current_value.float_val;
                float next = cur + static_cast<float>(dir) * item.step;
                if (next > item.max_value) next = (delta_direction == 0) ? item.min_value : item.max_value;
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
            case CRIMSON_CONTROL_BUTTON:
                trigger_button = true;
                break;
            default:
                return false;
        }
        if (value_changed) {
            mod.has_unsaved_changes = true;
        }
        updated = item.current_value;
    }

    if (out_new_value) *out_new_value = updated;

    if (delta_direction == 0) {
        NotifyItemActivated(mod_index, tab_index, section_index, item_index);
    }
    if (trigger_button) {
        if (btn_fn) SafeInvokeButtonClicked(btn_fn, tab_key.c_str(), item_key.c_str(), user_data);
        if (btn_handler.fn) SafeInvokeButtonHandler(btn_handler.fn, mod_id.c_str(), item_key.c_str(), btn_handler.user_data);
    }
    if (value_changed && changed_fn) {
        CrimsonSettingValue c_val = updated.ToC();
        SafeInvokeChanged(changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    } else if (ctrlType == CRIMSON_CONTROL_BUTTON && changed_fn) {
        CrimsonSettingValue c_val{};
        c_val.type = CRIMSON_VALUE_NONE;
        SafeInvokeChanged(changed_fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

bool ModRegistry::SetItemTextValue(std::size_t mod_index,
                                  std::size_t tab_index,
                                  std::size_t section_index,
                                  std::size_t item_index,
                                  const std::string& new_text) {
    std::string tab_key, item_key;
    OwnedSettingValue updated;
    CrimsonModOnSettingChangedFn fn = nullptr;
    void* user_data = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        if (tab_index >= mod.tabs.size()) return false;
        auto& tab = mod.tabs[tab_index];
        tab_key = tab.key;
        if (section_index >= tab.sections.size()) return false;
        auto& sec = tab.sections[section_index];
        if (item_index >= sec.items.size()) return false;

        auto& item = sec.items[item_index];
        if (item.read_only) return false;
        if (!IsCompatibleBindingValue(item.control_type, new_text)) return false;
        item.current_value.type = CRIMSON_VALUE_STRING;
        item.current_value.str_val = new_text.substr(0, item.max_length);
        mod.has_unsaved_changes = true;
        updated = item.current_value;
        item_key = item.key;
        fn = mod.on_setting_changed;
        user_data = mod.user_data;
    }
    if (fn) {
        CrimsonSettingValue c_val = updated.ToC();
        SafeInvokeChanged(fn, tab_key.c_str(), item_key.c_str(), &c_val, user_data);
    }
    return true;
}

bool ModRegistry::ResetToDefaults(std::size_t mod_index, int tab_index) {
    CrimsonModResetDefaultsFn reset_fn = nullptr;
    CrimsonModOnSettingChangedFn changed_fn = nullptr;
    void* user_data = nullptr;
    std::string tab_key;
    bool has_tab_key = false;

    struct PendingChange {
        std::string tab_key;
        std::string key;
        OwnedSettingValue val;
    };
    std::vector<PendingChange> fallback_changes;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];

        reset_fn = mod.reset_defaults;
        changed_fn = mod.on_setting_changed;
        user_data = mod.user_data;

        if (tab_index >= 0) {
            if (static_cast<std::size_t>(tab_index) >= mod.tabs.size()) return false;
            if (mod.tabs[tab_index].is_homepage) return false;
            tab_key = mod.tabs[tab_index].key;
            has_tab_key = true;
        }

        for (std::size_t t = 0; t < mod.tabs.size(); ++t) {
            if (tab_index >= 0 && static_cast<int>(t) != tab_index) continue;
            if (mod.tabs[t].is_homepage) continue;
            for (auto& sec : mod.tabs[t].sections) {
                for (auto& item : sec.items) {
                    if (item.read_only ||
                        item.control_type == CRIMSON_CONTROL_BUTTON ||
                        item.control_type == CRIMSON_CONTROL_LONG_TEXT ||
                        item.control_type == CRIMSON_CONTROL_CUSTOM_ROW ||
                        item.default_value.type == CRIMSON_VALUE_NONE) {
                        continue;
                    }
                    item.current_value = item.default_value;
                    mod.has_unsaved_changes = true;
                    if (!reset_fn) {
                        fallback_changes.push_back({ mod.tabs[t].key, item.key, item.current_value });
                    }
                }
            }
        }
        if (reset_fn) {
            mod.has_unsaved_changes = true;
        }
    }

    if (reset_fn) {
        SafeInvokeResetDefaults(reset_fn, has_tab_key ? tab_key.c_str() : nullptr, user_data);
    } else if (changed_fn) {
        for (const auto& ch : fallback_changes) {
            CrimsonSettingValue c_val = ch.val.ToC();
            SafeInvokeChanged(changed_fn, ch.tab_key.c_str(), ch.key.c_str(), &c_val, user_data);
        }
    }
    return true;
}

bool ModRegistry::SaveMod(std::size_t mod_index) {
    CrimsonModSaveSettingsFn save_fn = nullptr;
    CrimsonModSaveConfigFn save_cfg_fn = nullptr;
    void* user_data = nullptr;

    struct OwnedEntry {
        std::string       tab_key;
        std::string       item_key;
        OwnedSettingValue val;
    };
    std::vector<OwnedEntry> snapshot;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (mod_index >= m_mods.size()) return false;
        auto& mod = m_mods[mod_index];
        save_fn = mod.save_settings;
        save_cfg_fn = mod.on_save_config;
        user_data = mod.user_data;
        mod.has_unsaved_changes = false;

        if (save_cfg_fn) {
            for (const auto& tab : mod.tabs) {
                if (tab.is_homepage || !tab.content_loaded) continue;
                for (const auto& sec : tab.sections) {
                    for (const auto& item : sec.items) {
                        if (item.read_only ||
                            item.control_type == CRIMSON_CONTROL_BUTTON ||
                            item.control_type == CRIMSON_CONTROL_LONG_TEXT ||
                            item.control_type == CRIMSON_CONTROL_CUSTOM_ROW) {
                            continue;
                        }
                        snapshot.push_back({ tab.key, item.key, item.current_value });
                    }
                }
            }
        }
    }

    if (!save_fn && !save_cfg_fn) return false;
    if (save_cfg_fn) {
        std::vector<CrimsonModConfigEntry> c_entries;
        c_entries.reserve(snapshot.size());
        for (const auto& e : snapshot) {
            c_entries.push_back({ e.tab_key.c_str(), e.item_key.c_str(), e.val.ToC() });
        }
        SafeInvokeSaveConfig(save_cfg_fn, c_entries.empty() ? nullptr : c_entries.data(),
                             static_cast<std::uint32_t>(c_entries.size()), user_data);
    }
    if (save_fn) {
        SafeInvokeSaveSettings(save_fn, user_data);
    }
    return true;
}

bool ModRegistry::DiscardModChanges(std::size_t mod_index) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    auto& mod = m_mods[mod_index];
    mod.has_unsaved_changes = false;
    for (auto& tab : mod.tabs) {
        if (!tab.is_homepage) {
            tab.content_loaded = false;
            tab.sections.clear();
        }
    }
    ++m_revision;
    return true;
}

bool ModRegistry::HasUnsavedChanges(std::size_t mod_index) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mod_index >= m_mods.size()) return false;
    return m_mods[mod_index].has_unsaved_changes;
}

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

bool ModRegistry::UpdateTabContent(const std::string& mod_id, const std::string& tab_key, const CrimsonModTabContent* new_content) {
    std::vector<RegisteredSection> parsed;
    if (new_content && !ParseSections(*new_content, parsed)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (tab.key == tab_key) {
                if (new_content) {
                    tab.sections = std::move(parsed);
                    tab.content_loaded = true;
                    tab.loaded_lang_code = I18nManager::Instance().GetActiveLanguage();
                } else {
                    tab.content_loaded = false;
                    tab.sections.clear();
                }
                ++m_revision;
                return true;
            }
        }
        // 若页签尚未加载但传入了 new_content，仅标记页签待按需加载（不强制提前载入非当前页）
        return true;
    }
    return false;
}

bool ModRegistry::SetItemVisible(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, bool visible) {
    std::lock_guard<std::mutex> lock(m_mutex);
    bool updated = false;
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (!tab_key.empty() && tab.key != tab_key) continue;
            for (auto& sec : tab.sections) {
                for (auto& item : sec.items) {
                    if (item.key == item_key) {
                        item.hidden = !visible;
                        updated = true;
                    }
                }
            }
        }
    }
    if (updated) ++m_revision;
    return updated;
}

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

bool ModRegistry::SetCustomRowHeight(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, float height) {
    const float clamped = std::clamp(height, 24.0f, 600.0f);
    std::lock_guard<std::mutex> lock(m_mutex);
    bool updated = false;
    for (auto& mod : m_mods) {
        if (mod.mod_id != mod_id) continue;
        for (auto& tab : mod.tabs) {
            if (!tab_key.empty() && tab.key != tab_key) continue;
            for (auto& sec : tab.sections) {
                for (auto& item : sec.items) {
                    if (item.key == item_key) {
                        item.custom_height = clamped;
                        updated = true;
                    }
                }
            }
        }
    }
    if (updated) ++m_revision;
    return updated;
}

void ModRegistry::NotifyCustomRowEnter(const std::string& mod_id, const std::string& tab_key, const std::string& item_key) {
    CrimsonModCustomRowEnterFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_enter; ud = m.user_data; break; }
        }
    }
    if (fn) SafeInvokeCustomRowEnter(fn, tab_key.c_str(), item_key.c_str(), ud);
}

void ModRegistry::NotifyCustomRowExit(const std::string& mod_id, const std::string& tab_key, const std::string& item_key) {
    CrimsonModCustomRowExitFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_exit; ud = m.user_data; break; }
        }
    }
    if (fn) SafeInvokeCustomRowExit(fn, tab_key.c_str(), item_key.c_str(), ud);
}

void ModRegistry::RenderCustomRow(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomRenderContext& ctx) {
    CrimsonModCustomRowRenderFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_render; ud = m.user_data; break; }
        }
    }
    if (fn) SafeInvokeCustomRowRender(fn, tab_key.c_str(), item_key.c_str(), &ctx, ud);
}

bool ModRegistry::DispatchCustomRowInput(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomInputEvent& ev) {
    CrimsonModCustomRowInputFn fn = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& m : m_mods) {
            if (m.mod_id == mod_id) { fn = m.on_custom_row_input; ud = m.user_data; break; }
        }
    }
    return fn ? (SafeInvokeCustomRowInput(fn, tab_key.c_str(), item_key.c_str(), &ev, ud) != 0) : false;
}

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
        m_custom_page.active = true;
        m_custom_page.mod_id = mod_id;
        m_custom_page.page_id = page_id;
        m_custom_page.callbacks = *callbacks;
        m_custom_page.user_data = user_data;
        m_custom_page.entered = false;
        ++m_revision;
    }
    if (prev.active && prev.entered && prev.callbacks.on_exit) {
        SafeInvokeCustomPageExit(prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    EnsureCustomPageEntered();
    return true;
}

bool ModRegistry::CloseCustomPage(const std::string& mod_id) {
    ActiveCustomPage prev;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_custom_page.active) return false;
        if (!mod_id.empty() && m_custom_page.mod_id != mod_id) return false;
        prev = m_custom_page;
        m_custom_page = {};
        ++m_revision;
    }
    if (prev.entered && prev.callbacks.on_exit) {
        SafeInvokeCustomPageExit(prev.callbacks.on_exit, prev.page_id.c_str(), prev.user_data);
    }
    return true;
}

ActiveCustomPage ModRegistry::GetActiveCustomPage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_custom_page;
}

void ModRegistry::EnsureCustomPageEntered() {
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
    if (need_enter && cp.callbacks.on_enter) {
        SafeInvokeCustomPageEnter(cp.callbacks.on_enter, cp.page_id.c_str(), cp.user_data);
    }
}

void ModRegistry::RenderCustomPage(const CrimsonCustomRenderContext& ctx) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (cp.active && cp.callbacks.on_render) {
        SafeInvokeCustomPageRender(cp.callbacks.on_render, cp.page_id.c_str(), &ctx, cp.user_data);
    }
}

bool ModRegistry::DispatchCustomPageInput(const CrimsonCustomInputEvent& ev) {
    EnsureCustomPageEntered();
    ActiveCustomPage cp = GetActiveCustomPage();
    if (!cp.active || !cp.callbacks.on_input) return false;
    return SafeInvokeCustomPageInput(cp.callbacks.on_input, cp.page_id.c_str(), &ev, cp.user_data) != 0;
}

void ModRegistry::UpdateVisibleItemsSnapshot(const std::string& mod_id, std::vector<VisibleItemRecord> items) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_mod_id = mod_id;
    m_visible_items = std::move(items);
}

void ModRegistry::ClearVisibleItemsSnapshot() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_visible_mod_id.clear();
    m_visible_items.clear();
}

bool ModRegistry::GetVisibleItems(const std::string& mod_id, CrimsonVisibleItemInfo* out_items, std::uint32_t max_count, std::uint32_t* out_total_count) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_visible_mod_id != mod_id || m_visible_items.empty()) {
        if (out_total_count) *out_total_count = 0;
        return true;
    }
    if (out_total_count) *out_total_count = static_cast<std::uint32_t>(m_visible_items.size());
    if (out_items && max_count > 0) {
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

bool ModRegistry::RegisterOverlayLayer(const std::string& mod_id, const std::string& layer_id, const std::string& display_name,
                                       std::int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data) {
    if (mod_id.empty() || layer_id.empty() || !render_fn) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.display_name = display_name.empty() ? layer_id : display_name;
            l.z_order = z_order;
            l.render_fn = render_fn;
            l.user_data = user_data;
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
        user_data
    });
    ++m_revision;
    return true;
}

bool ModRegistry::UnregisterOverlayLayer(const std::string& mod_id, const std::string& layer_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto prev = m_overlay_layers.size();
    std::erase_if(m_overlay_layers, [&](const RegisteredOverlayLayer& l) {
        return l.mod_id == mod_id && l.layer_id == layer_id;
    });
    if (m_overlay_layers.size() != prev) {
        ++m_revision;
        return true;
    }
    return false;
}

bool ModRegistry::SetOverlayLayerOrder(const std::string& mod_id, const std::string& layer_id, std::int32_t z_order) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.z_order = z_order;
            ++m_revision;
            return true;
        }
    }
    return false;
}

bool ModRegistry::SetOverlayLayerEnabled(const std::string& mod_id, const std::string& layer_id, bool enabled) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& l : m_overlay_layers) {
        if (l.mod_id == mod_id && l.layer_id == layer_id) {
            l.enabled = enabled;
            ++m_revision;
            return true;
        }
    }
    return false;
}

std::vector<RegisteredOverlayLayer> ModRegistry::GetOverlayLayersSnapshot() const {
    std::vector<RegisteredOverlayLayer> out;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        out = m_overlay_layers;
    }
    std::stable_sort(out.begin(), out.end(), [](const RegisteredOverlayLayer& a, const RegisteredOverlayLayer& b) {
        return a.z_order < b.z_order;
    });
    return out;
}

bool ModRegistry::HasEnabledOverlayLayers() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& l : m_overlay_layers) {
        if (l.enabled && l.render_fn) return true;
    }
    return false;
}

void ModRegistry::RenderOverlayLayers(const CrimsonOverlayRenderContext& ctx) {
    const auto layers = GetOverlayLayersSnapshot();
    for (const auto& l : layers) {
        if (l.enabled && l.render_fn) {
            SafeInvokeOverlayRender(l.render_fn, l.layer_id.c_str(), &ctx, l.user_data);
        }
    }
}

std::string ModRegistry::FormatItemValue(const RegisteredItem& item) {
    switch (item.control_type) {
        case CRIMSON_CONTROL_TOGGLE:
            return item.current_value.bool_val
                       ? I18nManager::Instance().GetText("cmm_val_on", "ON")
                       : I18nManager::Instance().GetText("cmm_val_off", "OFF");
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
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON: {
            if (!item.options.empty()) {
                std::size_t idx = static_cast<std::size_t>(std::max<std::int32_t>(0, item.current_value.int_val));
                if (idx < item.options.size()) return item.options[idx];
            }
            return std::to_string(item.current_value.int_val);
        }
        case CRIMSON_CONTROL_KEYBIND:
        case CRIMSON_CONTROL_GAMEPAD_BIND:
            return item.current_value.str_val.empty()
                       ? I18nManager::Instance().GetText("cmm_val_unbound", "Unbound")
                       : item.current_value.str_val;
        case CRIMSON_CONTROL_BUTTON:
            return item.button_text.empty()
                       ? I18nManager::Instance().GetText("cmm_btn_trigger", "Run")
                       : item.button_text;
        case CRIMSON_CONTROL_TEXT:
        case CRIMSON_CONTROL_MULTILINE_TEXT:
            return item.current_value.str_val.empty() ? item.placeholder : item.current_value.str_val;
        case CRIMSON_CONTROL_DATE:
            return item.current_value.str_val.empty() ? "2026-01-01" : item.current_value.str_val;
        case CRIMSON_CONTROL_TIME:
            return item.current_value.str_val.empty() ? "12:00:00" : item.current_value.str_val;
        case CRIMSON_CONTROL_COLOR:
            return std::format("#{:02X}{:02X}{:02X}{:02X}",
                               item.current_value.color_val.r,
                               item.current_value.color_val.g,
                               item.current_value.color_val.b,
                               item.current_value.color_val.a);
        case CRIMSON_CONTROL_LONG_TEXT:
            return "";
        default:
            if (item.current_value.type == CRIMSON_VALUE_INT) return std::to_string(item.current_value.int_val);
            return item.current_value.str_val;
    }
}

} // namespace cmm

extern "C" {

CRIMSON_HOST_API int CrimsonModMenu_Register(const CrimsonModRegistration* reg) {
    if (!cmm::ModRegistry::Instance().RegisterMod(reg)) return 0;
    cmm::LogInfo("Registered mod id='%s' version='%s' homepage=%u",
                 reg->mod_id ? reg->mod_id : "?",
                 reg->mod_version ? reg->mod_version : "?",
                 static_cast<unsigned>(reg->has_homepage));
    return 1;
}

CRIMSON_HOST_API int CrimsonModMenu_Unregister(const char* mod_id) {
    if (!mod_id || !mod_id[0]) return 0;
    const bool ok = cmm::ModRegistry::Instance().UnregisterMod(mod_id);
    if (ok) cmm::LogInfo("Unregistered mod id='%s'", mod_id);
    return ok ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_RefreshTab(const char* mod_id, const char* tab_key) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::ModRegistry::Instance().RefreshTab(mod_id, tab_key ? tab_key : "") ? 1 : 0;
}

CRIMSON_HOST_API void CrimsonModMenu_RefreshModList(void) {
    cmm::ModRegistry::Instance().RefreshModList();
}

CRIMSON_HOST_API int CrimsonModMenu_SetItemTitle(const char* mod_id, const char* tab_key, const char* item_key, const char* new_title) {
    if (!mod_id || !item_key || !new_title) return 0;
    return cmm::ModRegistry::Instance().SetItemTitle(mod_id, tab_key ? tab_key : "", item_key, new_title) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetItemDescription(const char* mod_id, const char* tab_key, const char* item_key, const char* new_description) {
    if (!mod_id || !item_key || !new_description) return 0;
    return cmm::ModRegistry::Instance().SetItemDescription(mod_id, tab_key ? tab_key : "", item_key, new_description) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetItemValue(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonSettingValue* new_value) {
    if (!mod_id || !item_key || !new_value) return 0;
    return cmm::ModRegistry::Instance().SetItemValue(mod_id, tab_key ? tab_key : "", item_key,
                                                     cmm::OwnedSettingValue::FromC(*new_value)) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn fn, void* user_data) {
    if (!mod_id || !item_key) return 0;
    return cmm::ModRegistry::Instance().RegisterButtonHandler(mod_id, item_key, fn, user_data) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn fn, void* user_data) {
    if (!mod_id || !item_key) return 0;
    return cmm::ModRegistry::Instance().RegisterItemActivatedHandler(mod_id, item_key, fn, user_data) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_UpdateTabs(const char* mod_id) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::ModRegistry::Instance().UpdateTabs(mod_id) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content) {
    if (!mod_id || !mod_id[0] || !tab_key || !tab_key[0]) return 0;
    return cmm::ModRegistry::Instance().UpdateTabContent(mod_id, tab_key, new_content) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetItemVisible(const char* mod_id, const char* tab_key, const char* item_key, int visible) {
    if (!mod_id || !item_key) return 0;
    return cmm::ModRegistry::Instance().SetItemVisible(mod_id, tab_key ? tab_key : "", item_key, visible != 0) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible) {
    if (!mod_id || !section_key) return 0;
    return cmm::ModRegistry::Instance().SetSectionVisible(mod_id, tab_key ? tab_key : "", section_key, visible != 0) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetCustomRowHeight(const char* mod_id, const char* tab_key, const char* item_key, float height) {
    if (!mod_id || !item_key) return 0;
    return cmm::ModRegistry::Instance().SetCustomRowHeight(mod_id, tab_key ? tab_key : "", item_key, height) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data) {
    if (!mod_id || !page_id || !callbacks) return 0;
    return cmm::ModRegistry::Instance().OpenCustomPage(mod_id, page_id, callbacks, user_data) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_CloseCustomPage(const char* mod_id) {
    return cmm::ModRegistry::Instance().CloseCustomPage(mod_id ? mod_id : "") ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::ModRegistry::Instance().GetVisibleItems(mod_id, out_items, max_count, out_total_count) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_IsMenuOpen(void) {
    return cmm::Overlay::Instance().IsOpen() ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data) {
    if (!mod_id || !layer_id || !render_fn) return 0;
    return cmm::ModRegistry::Instance().RegisterOverlayLayer(mod_id, layer_id, display_name ? display_name : layer_id, z_order, render_fn, user_data) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_UnregisterOverlayLayer(const char* mod_id, const char* layer_id) {
    if (!mod_id || !layer_id) return 0;
    return cmm::ModRegistry::Instance().UnregisterOverlayLayer(mod_id, layer_id) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order) {
    if (!mod_id || !layer_id) return 0;
    return cmm::ModRegistry::Instance().SetOverlayLayerOrder(mod_id, layer_id, z_order) ? 1 : 0;
}

CRIMSON_HOST_API int CrimsonModMenu_SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, int enabled) {
    if (!mod_id || !layer_id) return 0;
    return cmm::ModRegistry::Instance().SetOverlayLayerEnabled(mod_id, layer_id, enabled != 0) ? 1 : 0;
}

} // extern "C"
