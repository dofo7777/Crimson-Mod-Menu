#include "cmm_ui_model.h"
#include "cmm_ui_theme.h"
#include "../../bridge/cmm_i18n.h"
#include "crimson_mod_menu.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cmm::ui {

std::wstring Utf8ToWide(const std::string& u8) {
    if (u8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, u8.c_str(), static_cast<int>(u8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.c_str(), static_cast<int>(u8.size()), w.data(), n);
    return w;
}

std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || !wstr[0]) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), n, nullptr, nullptr);
    return out;
}

void PopBackUtf8(std::string& s) {
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.back());
        s.pop_back();
        if ((c & 0xC0u) != 0x80u) break;
    }
}

std::size_t PrevUtf8Boundary(const std::string& s, std::size_t pos) noexcept {
    if (pos == 0 || s.empty()) return 0;
    std::size_t i = std::min(pos, s.size()) - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) {
        --i;
    }
    return i;
}

std::size_t NextUtf8Boundary(const std::string& s, std::size_t pos) noexcept {
    if (pos >= s.size()) return s.size();
    std::size_t i = pos + 1;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) {
        ++i;
    }
    return i;
}

bool PointInRect(float px, float py, const D2D1_RECT_F& r) noexcept {
    return r.right > r.left && r.bottom > r.top &&
           px >= r.left && px <= r.right && py >= r.top && py <= r.bottom;
}

bool ParseHexColor(const std::string& text, CrimsonColorRGBA& out) {
    std::string hex;
    for (char c : text) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            hex.push_back(c);
        }
    }
    if (hex.size() != 6u && hex.size() != 8u) return false;
    unsigned r = 0, g = 0, b = 0, a = 255;
    if (hex.size() == 6u) {
        if (std::sscanf(hex.c_str(), "%02x%02x%02x", &r, &g, &b) != 3) return false;
    } else {
        if (std::sscanf(hex.c_str(), "%02x%02x%02x%02x", &r, &g, &b, &a) != 4) return false;
    }
    out = { static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
            static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(a) };
    return true;
}

std::string FormatKeybindDisplay(const std::string& raw) {
    if (raw.empty()) {
        return I18nManager::Instance().GetText("cmm_val_unbound", "Unbound");
    }
    crimson::Binding b{};
    if (!crimson::ParseBinding(raw, b)) return raw;
    std::string label;
    if (b.gamepad) {
        static constexpr const char* kPadNames[] = {
            "↑", "↓", "←", "→", "Menu", "View", "LS", "RS",
            "LB", "RB", nullptr, nullptr, "A", "B", "X", "Y", "LT", "RT"
        };
        for (unsigned i = 0; i < std::size(kPadNames); ++i) {
            if (kPadNames[i] && (b.code & (1u << i))) {
                if (!label.empty()) label += " + ";
                label += kPadNames[i];
            }
        }
    } else {
        if (b.modifiers & 1) label += "Ctrl + ";
        if (b.modifiers & 2) label += "Alt + ";
        if (b.modifiers & 4) label += "Shift + ";
        wchar_t keyName[80]{};
        const unsigned scan = MapVirtualKeyW(b.code, MAPVK_VK_TO_VSC_EX);
        const LONG lp = static_cast<LONG>(((scan & 0xFFu) << 16) | ((scan >> 8) ? (1u << 24) : 0u));
        if (GetKeyNameTextW(lp, keyName, static_cast<int>(std::size(keyName))) > 0) {
            label += WideToUtf8(keyName);
        } else {
            label += "VK_" + std::to_string(b.code);
        }
    }
    return label.empty() ? raw : label;
}

std::string FormatItemValueText(const RegisteredItem& item) {
    switch (item.control_type) {
        case CRIMSON_CONTROL_TOGGLE:
            return item.current_value.bool_val
                       ? I18nManager::Instance().GetText("cmm_val_on", "ON")
                       : I18nManager::Instance().GetText("cmm_val_off", "OFF");
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON: {
            const int idx = item.current_value.int_val;
            if (idx >= 0 && static_cast<std::size_t>(idx) < item.options.size()) {
                return item.options[static_cast<std::size_t>(idx)];
            }
            return std::to_string(idx);
        }
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER: {
            char buf[64]{};
            if (item.is_integer || item.current_value.type == CRIMSON_VALUE_INT) {
                const int v = (item.current_value.type == CRIMSON_VALUE_INT)
                                  ? item.current_value.int_val
                                  : static_cast<int>(std::lround(item.current_value.float_val));
                std::snprintf(buf, sizeof(buf), item.value_format.empty() ? "%d" : item.value_format.c_str(), v);
            } else {
                std::snprintf(buf, sizeof(buf), item.value_format.empty() ? "%.2f" : item.value_format.c_str(), item.current_value.float_val);
            }
            return buf;
        }
        case CRIMSON_CONTROL_BUTTON:
            return item.button_text.empty()
                       ? I18nManager::Instance().GetText("cmm_btn_trigger", "Run")
                       : item.button_text;
        case CRIMSON_CONTROL_COLOR: {
            char buf[32]{};
            const auto& c = item.current_value.color_val;
            std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
            return buf;
        }
        case CRIMSON_CONTROL_KEYBIND:
            return FormatKeybindDisplay(item.current_value.str_val);
        case CRIMSON_CONTROL_TEXT:
        case CRIMSON_CONTROL_MULTILINE_TEXT:
            return item.current_value.str_val;
        case CRIMSON_CONTROL_DATE:
            return item.current_value.str_val.empty() ? "2026-01-01" : item.current_value.str_val;
        case CRIMSON_CONTROL_TIME:
            return item.current_value.str_val.empty() ? "12:00:00" : item.current_value.str_val;
        case CRIMSON_CONTROL_LONG_TEXT:
            return {};
    }
    return ModRegistry::FormatItemValue(item);
}

std::string LocalizedLabel(const std::string& lang, const char* zhCn, const char* zhTw, const char* eng) {
    if (lang == "zho-cn" || lang == "zh-cn") return zhCn;
    if (lang == "zho-tw" || lang == "zh-tw") return zhTw;
    return eng;
}

void UiModel::Rebuild(const std::string& langCode) {
    tabs.clear();
    rows.clear();

    auto& registry = ModRegistry::Instance();
    if (!inDetail) {
        registry.EnsureModListInfoLoaded(langCode);
    }

    auto mods = registry.GetModsSnapshot();
    if (mods.empty()) {
        inDetail = false;
        selectedRowIndex = 0;
        return;
    }

    std::size_t activeIdx = SIZE_MAX;
    if (inDetail) {
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].mod_id == activeModId) {
                activeIdx = i;
                break;
            }
        }
        if (activeIdx == SIZE_MAX) {
            inDetail = false;
            activeModId.clear();
        }
    }

    if (!inDetail) {
        // Level 1：顶部页签栏显示“模组菜单”单一页签，下方列出已注册模组
        TabItem rootTab;
        rootTab.display_title = I18nManager::Instance().GetText("cmm_tab_mod_menu", "Mod Menu");
        tabs.push_back(std::move(rootTab));
        activeTabIndex = 0;

        for (std::size_t mi = 0; mi < mods.size(); ++mi) {
            const auto& mod = mods[mi];
            DisplayRow row;
            row.kind = RowKind::ModHeader;
            row.mod_id = mod.mod_id;
            row.mod_index = mi;
            row.title_utf8 = !mod.mod_name.empty() ? mod.mod_name : mod.fallback_name;
            if (row.title_utf8.empty()) row.title_utf8 = mod.mod_id;
            row.desc_utf8 = mod.mod_description;
            if (!mod.mod_version.empty()) row.subtitle_utf8 = "v" + mod.mod_version;
            if (!mod.mod_author.empty()) {
                if (!row.subtitle_utf8.empty()) row.subtitle_utf8 += "  |  ";
                row.subtitle_utf8 += mod.mod_author;
            }
            row.row_height = Layout::kRowHeight;
            rows.push_back(std::move(row));
        }
        EnsureValidFocus(1);
        return;
    }

    // Level 2：模组详情页 —— 按需请求页签列表与当前激活页签内容
    registry.EnsureModTabsLoaded(activeIdx, langCode);
    mods = registry.GetModsSnapshot();
    if (activeIdx >= mods.size()) {
        inDetail = false;
        return;
    }
    if (activeTabIndex >= mods[activeIdx].tabs.size()) activeTabIndex = 0;
    if (!mods[activeIdx].tabs.empty()) {
        registry.EnsureTabContentLoaded(activeIdx, activeTabIndex, langCode);
        mods = registry.GetModsSnapshot();
    }

    const auto& mod = mods[activeIdx];
    activeModIndex = activeIdx;
    activeModName = !mod.mod_name.empty() ? mod.mod_name : mod.fallback_name;
    if (activeModName.empty()) activeModName = mod.mod_id;

    for (std::size_t ti = 0; ti < mod.tabs.size(); ++ti) {
        const auto& tab = mod.tabs[ti];
        TabItem t;
        t.mod_id = mod.mod_id;
        t.tab_key = tab.key;
        t.tab_index = ti;
        t.display_title = !tab.title.empty() ? tab.title : tab.key;
        tabs.push_back(std::move(t));
    }

    if (tabs.empty()) return;
    if (activeTabIndex >= tabs.size()) activeTabIndex = 0;

    const auto& activeTab = mod.tabs[activeTabIndex];
    if (activeTab.is_homepage) {
        DisplayRow hrow;
        hrow.kind = RowKind::LongText;
        hrow.mod_id = mod.mod_id;
        hrow.mod_index = activeIdx;
        hrow.tab_index = activeTabIndex;
        hrow.title_utf8 = !mod.homepage.title.empty() ? mod.homepage.title : activeModName;
        std::string meta;
        if (!mod.mod_version.empty()) meta += "v" + mod.mod_version;
        if (!mod.mod_author.empty()) {
            if (!meta.empty()) meta += "  |  ";
            meta += mod.mod_author;
        }
        hrow.desc_utf8 = meta.empty() ? mod.homepage.summary : (meta + "\n\n" + mod.homepage.summary);
        int lines = 2;
        for (char c : hrow.desc_utf8) {
            if (c == '\n') ++lines;
        }
        lines += static_cast<int>(hrow.desc_utf8.size() / 84u);
        hrow.row_height = std::clamp(64.0f + static_cast<float>(lines) * 26.0f, 120.0f, 520.0f);
        rows.push_back(std::move(hrow));
        EnsureValidFocus(1);
        return;
    }

    for (std::size_t si = 0; si < activeTab.sections.size(); ++si) {
        const auto& sec = activeTab.sections[si];
        if (!sec.title.empty()) {
            DisplayRow srow;
            srow.kind = RowKind::Section;
            srow.mod_id = mod.mod_id;
            srow.mod_index = activeIdx;
            srow.tab_index = activeTabIndex;
            srow.sec_index = si;
            srow.title_utf8 = sec.title;
            srow.row_height = Layout::kRowHeight;
            rows.push_back(std::move(srow));
        }

        for (std::size_t ii = 0; ii < sec.items.size(); ++ii) {
            const auto& item = sec.items[ii];
            DisplayRow row;
            row.mod_id = mod.mod_id;
            row.mod_index = activeIdx;
            row.tab_index = activeTabIndex;
            row.sec_index = si;
            row.item_index = ii;
            row.item = item;
            row.title_utf8 = !item.title.empty() ? item.title : item.key;
            row.desc_utf8 = item.description;
            row.row_height = Layout::kRowHeight;

            const auto& cur = item.current_value;
            const auto& def = item.default_value;
            if (cur.type == def.type) {
                if (cur.type == CRIMSON_VALUE_BOOL) row.is_modified = (cur.bool_val != def.bool_val);
                else if (cur.type == CRIMSON_VALUE_INT) row.is_modified = (cur.int_val != def.int_val);
                else if (cur.type == CRIMSON_VALUE_FLOAT) row.is_modified = (std::fabs(cur.float_val - def.float_val) > 0.001f);
                else if (cur.type == CRIMSON_VALUE_STRING) row.is_modified = (cur.str_val != def.str_val);
                else if (cur.type == CRIMSON_VALUE_COLOR) {
                    row.is_modified = (cur.color_val.r != def.color_val.r || cur.color_val.g != def.color_val.g ||
                                       cur.color_val.b != def.color_val.b || cur.color_val.a != def.color_val.a);
                }
            }

            switch (item.control_type) {
                case CRIMSON_CONTROL_TOGGLE:      row.kind = RowKind::Toggle; break;
                case CRIMSON_CONTROL_SLIDER:      row.kind = RowKind::Slider; break;
                case CRIMSON_CONTROL_NUMBER:      row.kind = RowKind::Number; break;
                case CRIMSON_CONTROL_DROPDOWN:    row.kind = RowKind::Dropdown; break;
                case CRIMSON_CONTROL_ENUM_BUTTON: row.kind = RowKind::EnumButton; break;
                case CRIMSON_CONTROL_BUTTON:      row.kind = RowKind::Button; break;
                case CRIMSON_CONTROL_KEYBIND:     row.kind = RowKind::Keybind; break;
                case CRIMSON_CONTROL_TEXT: {
                    row.kind = RowKind::Text;
                    const bool hasNewline = item.current_value.str_val.find('\n') != std::string::npos;
                    const bool isBeingEditedMultiline = isEditingText && editingMultiline &&
                                                        editingRowIndex == rows.size();
                    row.is_multiline_text = (item.max_length > 128u) || hasNewline || isBeingEditedMultiline;
                    if (row.is_multiline_text) {
                        row.row_height = Layout::kMultilineRowH;
                    }
                    break;
                }
                case CRIMSON_CONTROL_MULTILINE_TEXT:
                    row.kind = RowKind::Text;
                    row.is_multiline_text = true;
                    row.row_height = Layout::kMultilineRowH;
                    break;
                case CRIMSON_CONTROL_DATE:        row.kind = RowKind::Date; break;
                case CRIMSON_CONTROL_TIME:        row.kind = RowKind::Time; break;
                case CRIMSON_CONTROL_COLOR:       row.kind = RowKind::ColorHeader; break;
                case CRIMSON_CONTROL_LONG_TEXT: {
                    row.kind = RowKind::LongText;
                    int lines = 2;
                    for (char c : row.desc_utf8) {
                        if (c == '\n') ++lines;
                    }
                    lines += static_cast<int>(row.desc_utf8.size() / 84u);
                    row.row_height = std::clamp(48.0f + static_cast<float>(lines) * 26.0f, 96.0f, 360.0f);
                    break;
                }
            }

            const std::string colorKey = mod.mod_id + ":" + item.key;
            const bool colorExpanded = (row.kind == RowKind::ColorHeader) && expandedColors.contains(colorKey);
            row.expanded = colorExpanded;
            rows.push_back(row);

            if (colorExpanded) {
                static constexpr const char* kChKeys[4]      = { "cmm_color_r", "cmm_color_g", "cmm_color_b", "cmm_color_a" };
                static constexpr const char* kChFallbacks[4] = { "  Red (R)", "  Green (G)", "  Blue (B)", "  Alpha (A)" };
                for (std::uint8_t ch = 0; ch < 4; ++ch) {
                    DisplayRow crow;
                    crow.kind = RowKind::ColorChannel;
                    crow.mod_id = mod.mod_id;
                    crow.mod_index = activeIdx;
                    crow.tab_index = activeTabIndex;
                    crow.sec_index = si;
                    crow.item_index = ii;
                    crow.sub_index = ch;
                    crow.item = item;
                    crow.title_utf8 = I18nManager::Instance().GetText(kChKeys[ch], kChFallbacks[ch]);
                    crow.desc_utf8 = row.desc_utf8;
                    crow.row_height = Layout::kRowHeight;
                    rows.push_back(std::move(crow));
                }
                DisplayRow hrow;
                hrow.kind = RowKind::ColorHex;
                hrow.mod_id = mod.mod_id;
                hrow.mod_index = activeIdx;
                hrow.tab_index = activeTabIndex;
                hrow.sec_index = si;
                hrow.item_index = ii;
                hrow.item = item;
                hrow.title_utf8 = I18nManager::Instance().GetText("cmm_color_hex", "  Hex (#RRGGBBAA)");
                hrow.desc_utf8 = row.desc_utf8;
                hrow.row_height = Layout::kRowHeight;
                rows.push_back(std::move(hrow));
            }
        }
    }
    EnsureValidFocus(1);
}

void UiModel::EnsureValidFocus(int preferDir) {
    if (rows.empty()) {
        selectedRowIndex = 0;
        return;
    }
    if (selectedRowIndex >= rows.size()) selectedRowIndex = rows.size() - 1;
    if (rows[selectedRowIndex].IsFocusable()) return;

    const int step = preferDir >= 0 ? 1 : -1;
    for (int i = static_cast<int>(selectedRowIndex) + step; i >= 0 && i < static_cast<int>(rows.size()); i += step) {
        if (rows[static_cast<std::size_t>(i)].IsFocusable()) {
            selectedRowIndex = static_cast<std::size_t>(i);
            return;
        }
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].IsFocusable()) {
            selectedRowIndex = i;
            return;
        }
    }
}

void UiModel::ScrollFocusIntoView() {
    if (selectedRowIndex >= rows.size()) return;
    float top = 0.0f;
    for (std::size_t i = 0; i < selectedRowIndex; ++i) {
        top += rows[i].row_height + Layout::kRowGap;
    }
    const float bottom = top + rows[selectedRowIndex].row_height;
    // 对齐游戏 focus-scroll-mode="follow"：留出 1 行舒适边距，不贴边截断
    constexpr float kMargin = Layout::kRowHeight + Layout::kRowGap;
    const float listH = std::max(100.0f, visibleListHeight);
    if (top - kMargin < targetScrollOffset) {
        targetScrollOffset = std::max(0.0f, top - kMargin);
    } else if (bottom + kMargin > targetScrollOffset + listH) {
        targetScrollOffset = bottom + kMargin - listH;
    }
    const float maxScroll = std::max(0.0f, totalContentHeight - listH);
    targetScrollOffset = std::clamp(targetScrollOffset, 0.0f, maxScroll);
}

void UiModel::SetStatusBanner(const std::string& text) {
    statusBanner = text;
    statusBannerExpireTick = GetTickCount64() + 3000;
}

} // namespace cmm::ui
