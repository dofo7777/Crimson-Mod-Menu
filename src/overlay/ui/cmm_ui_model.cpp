// 覆盖层 UI 数据模型：UTF-8/宽字符与光标工具、按控件类型格式化显示值，以及两级导航（模组列表 -> 模组详情）的页签/行重建
// Overlay UI model: UTF-8/wide-string and cursor helpers, per-control value formatting, and two-level navigation (mod list -> mod detail) tab/row rebuild
#include "cmm_ui_model.h"
#include "cmm_ui_gamepad.h"
#include "cmm_ui_theme.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cmm::ui {

namespace {

// 折叠单个 ASCII 大写字母为小写（不依赖区域设置）
// Fold a single ASCII uppercase letter to lowercase (locale-independent)
unsigned char LowerAscii(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
}

// 解析模组在列表中的展示名称
// Resolve the display name shown for a mod in the list
std::string_view ResolveModDisplayName(const RegisteredMod& mod) noexcept {
    if (!mod.mod_name.empty()) return mod.mod_name;
    if (!mod.fallback_name.empty()) return mod.fallback_name;
    return mod.mod_id;
}

// 自然排序比较（0-9 在 A-Z 前，ASCII 不区分大小写，连续数字按数值比较）
// Natural sort comparator (0-9 before A-Z, ASCII case-insensitive, numeric runs compared by value)
int CompareModNamesNatural(std::string_view a, std::string_view b) noexcept {
    std::size_t ia = 0;
    std::size_t ib = 0;
    const auto isDigit = [](unsigned char c) noexcept { return c >= '0' && c <= '9'; };
    while (ia < a.size() && ib < b.size()) {
        const auto ca = static_cast<unsigned char>(a[ia]);
        const auto cb = static_cast<unsigned char>(b[ib]);
        if (isDigit(ca) && isDigit(cb)) {
            const std::size_t startA = ia;
            const std::size_t startB = ib;
            while (ia < a.size() && isDigit(static_cast<unsigned char>(a[ia]))) ++ia;
            while (ib < b.size() && isDigit(static_cast<unsigned char>(b[ib]))) ++ib;
            std::size_t sigA = startA;
            std::size_t sigB = startB;
            while (sigA < ia && a[sigA] == '0') ++sigA;
            while (sigB < ib && b[sigB] == '0') ++sigB;
            const std::size_t lenSigA = ia - sigA;
            const std::size_t lenSigB = ib - sigB;
            if (lenSigA != lenSigB) return lenSigA < lenSigB ? -1 : 1;
            for (std::size_t k = 0; k < lenSigA; ++k) {
                if (a[sigA + k] != b[sigB + k]) return a[sigA + k] < b[sigB + k] ? -1 : 1;
            }
            const std::size_t lenA = ia - startA;
            const std::size_t lenB = ib - startB;
            if (lenA != lenB) return lenA < lenB ? -1 : 1;
            continue;
        }
        const unsigned char la = LowerAscii(ca);
        const unsigned char lb = LowerAscii(cb);
        if (la != lb) return la < lb ? -1 : 1;
        ++ia;
        ++ib;
    }
    if (ia != a.size()) return 1;
    if (ib != b.size()) return -1;
    return 0;
}

// 不区分大小写的 UTF-8 子串匹配（ASCII 折叠小写，非 ASCII 按原字节匹配）
// Case-insensitive UTF-8 substring match (ASCII folded to lowercase, non-ASCII matched verbatim)
bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    const std::size_t limit = haystack.size() - needle.size();
    for (std::size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (LowerAscii(static_cast<unsigned char>(haystack[i + j])) !=
                LowerAscii(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

} // namespace

void FileBrowserModal::FilterOptions(const std::string& query) {
    if (!IsDropdown()) return;
    optionQuery = query;
    matches.clear();
    matches.reserve(dropdown.size());
    selectedEntry = 0;
    for (std::size_t i = 0; i < dropdown.size(); ++i) {
        if (!ContainsCaseInsensitive(dropdown[i], query)) continue;
        if (i == currentOption) selectedEntry = matches.size();
        matches.push_back(static_cast<std::uint32_t>(i));
    }
    const float stride = Layout::kRowHeight + Layout::kRowGap;
    scrollOffset = targetScrollOffset = selectedEntry > 1 ? (selectedEntry - 1) * stride : 0.0f;
    isDraggingScrollbar = false;
    confirmation = {};
}

// 绘制和鼠标命中使用相同的半开区间，包括两端部分可见的行。
// Drawing and hit testing share a half-open range, including partially visible rows at both edges.
std::pair<std::size_t, std::size_t> FileBrowserModal::VisibleRange() const {
    const float stride = Layout::kRowHeight + Layout::kRowGap;
    const float top = std::floor(listBounds.top - scrollOffset);
    const auto first = static_cast<std::size_t>(std::max(0.0f, std::floor((listBounds.top - top) / stride)));
    const auto end = static_cast<std::size_t>(std::max(0.0f, std::ceil((listBounds.bottom - top) / stride)));
    return {std::min(first, EntryCount()), std::min(end, EntryCount())};
}

gfx::Rect FileBrowserModal::EntryBounds(std::size_t index) const {
    const float y = std::floor(listBounds.top - scrollOffset) + index * (Layout::kRowHeight + Layout::kRowGap);
    return gfx::MakeRect(listBounds.left, y, listBounds.right, y + Layout::kRowHeight);
}

// UTF-8 转宽字符串（供排版与绘制使用）
// Convert UTF-8 to a wide string (for layout and rendering)
std::wstring Utf8ToWide(const std::string& u8) {
    if (u8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, u8.c_str(), static_cast<int>(u8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.c_str(), static_cast<int>(u8.size()), w.data(), n);
    return w;
}

// 宽字符串转 UTF-8（返回长度含 NUL，故分配时减 1）
// Convert a wide string to UTF-8 (returned length includes the NUL, so allocate one less)
std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || !wstr[0]) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), n, nullptr, nullptr);
    return out;
}

// 弹出末尾一个完整 UTF-8 字符（0x80-0xBF 续字节一并跳过）
// Pop the last complete UTF-8 character (continuation bytes 0x80-0xBF are skipped together)
void PopBackUtf8(std::string& s) {
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.back());
        s.pop_back();
        if ((c & 0xC0u) != 0x80u) break;
    }
}

// 返回 pos 之前最近一个 UTF-8 字符边界（用于光标左移）
// Return the nearest UTF-8 character boundary before pos (for caret left movement)
std::size_t PrevUtf8Boundary(const std::string& s, std::size_t pos) noexcept {
    if (pos == 0 || s.empty()) return 0;
    std::size_t i = std::min(pos, s.size()) - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) {
        --i;
    }
    return i;
}

// 返回 pos 之后下一个 UTF-8 字符边界（用于光标右移）
// Return the next UTF-8 character boundary after pos (for caret right movement)
std::size_t NextUtf8Boundary(const std::string& s, std::size_t pos) noexcept {
    if (pos >= s.size()) return s.size();
    std::size_t i = pos + 1;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) {
        ++i;
    }
    return i;
}

// 点是否在矩形内（1920x1080 设计坐标系命中测试，要求矩形非退化）
// Point-in-rect hit test in the 1920x1080 design space (rect must be non-degenerate)
bool PointInRect(float px, float py, const gfx::Rect& r) noexcept {
    return r.right > r.left && r.bottom > r.top &&
           px >= r.left && px <= r.right && py >= r.top && py <= r.bottom;
}

// 解析 #RRGGBB / #RRGGBBAA 十六进制颜色；'#' 等非十六进制字符会被忽略
// Parse a #RRGGBB / #RRGGBBAA hex color; non-hex characters such as '#' are ignored
bool ParseHexColor(const std::string& text, CrimsonColorRGBA& out, bool rgbOnly) {
    std::string hex;
    for (char c : text) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            hex.push_back(c);
        }
    }
    if (hex.size() != 6u && (rgbOnly || hex.size() != 8u)) return false;
    unsigned r = 0, g = 0, b = 0, a = 255;
    // 6 位：RGB，Alpha 默认 255
    // 6 digits: RGB, alpha defaults to 255
    if (hex.size() == 6u) {
        if (std::sscanf(hex.c_str(), "%02x%02x%02x", &r, &g, &b) != 3) return false;
    } else {
        // 8 位：RRGGBBAA
        // 8 digits: RRGGBBAA
        if (std::sscanf(hex.c_str(), "%02x%02x%02x%02x", &r, &g, &b, &a) != 4) return false;
    }
    out = { static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
            static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(a) };
    return true;
}

wchar_t KeyboardPunctuationLegend(unsigned vk) {
    if (!IsKeyboardPunctuationKey(vk)) return 0;
    const auto hwnd = OverlayInput::Instance().GetAttachedWindow();
    const DWORD thread = hwnd ? GetWindowThreadProcessId(hwnd, nullptr) : 0;
    const HKL layout = GetKeyboardLayout(thread);
    // The high bit marks a dead key, such as ABNT's tilde.
    const UINT character = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout) & 0x7fffffff;
    return character > L' ' && character <= 0xffff ? static_cast<wchar_t>(character) : 0;
}

// 把内部按键绑定串格式化为可读标签：手柄按位显示键名，键鼠显示修饰键 + 本地化键名
// Format an internal binding string into a readable label: gamepad buttons by bitmask, keyboard as modifiers + localized key name
std::string FormatKeybindDisplay(const std::string& raw, bool gamepad) {
    // 未绑定：本地化“Unbound”
    // Unbound: localized "Unbound"
    if (raw.empty()) {
        return I18nManager::Instance().GetText("cmm_val_unbound", "Unbound");
    }
    crimson::Binding b{};
    if (!crimson::ParseBinding(raw, b, gamepad)) return raw;
    std::string label;
    // 手柄：按位枚举键名
    // Gamepad: enumerate button names by bit
    if (b.gamepad) {
        // [GameCSS] cdcommon.css:251 .keyguide-ps5-select 对应位 18，即使手动切换图标风格也保留触摸板含义。
        // [GameCSS] cdcommon.css:251 .keyguide-ps5-select maps to bit 18. Keep the touchpad label across manual style changes.
        static constexpr const char* kPadNames[] = {
            "↑", "↓", "←", "→", "Menu", "View", "LS", "RS",
            "LB", "RB", nullptr, nullptr, "A", "B", "X", "Y", "LT", "RT", "Touchpad"
        };
        // [GameCSS] cdcommon.css:262-296 .keyguide-ps5-*：文本回退与所选的原生 PlayStation 图标一致。
        // [GameCSS] cdcommon.css:262-296 .keyguide-ps5-*: fallback labels match the selected native PlayStation icons.
        static constexpr const char* kPsNames[] = {
            "↑", "↓", "←", "→", "Options", "Create", "L3", "R3",
            "L1", "R1", nullptr, nullptr, "×", "○", "□", "△", "L2", "R2", "Touchpad"
        };
        const auto& names = HostConfigStore::Instance().GetGamepadIconStyle() == GamepadIconStyle::PlayStation
            ? kPsNames : kPadNames;
        for (const unsigned i : kPadIconOrder) {
            if (names[i] && (b.code & (1u << i))) {
                if (!label.empty()) label += " + ";
                label += names[i];
            }
        }
    } else {
        // 键鼠：先拼修饰键；修饰位 bit0=Ctrl, bit1=Alt, bit2=Shift
        // Keyboard: prepend modifiers first; modifier bits: bit0=Ctrl, bit1=Alt, bit2=Shift
        if (b.modifiers & 1) label += "Ctrl + ";
        if (b.modifiers & 2) label += "Alt + ";
        if (b.modifiers & 4) label += "Shift + ";
        if (const auto character = KeyboardPunctuationLegend(b.code)) {
            const wchar_t legend[] = {character, L'\0'};
            label += WideToUtf8(legend);
            return label;
        }
        if (b.code == VK_APPS) return label + "Menu";
        // GetKeyNameTextW cannot distinguish Pause (E1 1D) from right Ctrl (E0 1D) here.
        if (b.code == VK_PAUSE) return label + crimson::binding_detail::KeyName(b.code);
        wchar_t keyName[80]{};
        // 虚拟键码 -> 扩展扫描码，供 GetKeyNameTextW 取本地化键名
        // Virtual-key code -> extended scan code, for GetKeyNameTextW to fetch the localized key name
        const unsigned scan = MapVirtualKeyW(b.code, MAPVK_VK_TO_VSC_EX);
        const LONG lp = static_cast<LONG>(((scan & 0xFFu) << 16) | ((scan >> 8) ? (1u << 24) : 0u));
        if (GetKeyNameTextW(lp, keyName, static_cast<int>(std::size(keyName))) > 0) {
            label += WideToUtf8(keyName);
        } else {
            // Fall back to the name used in saved bindings when Windows has no key name.
            label += crimson::binding_detail::KeyName(b.code);
        }
    }
    return label.empty() ? raw : label;
}

// 按控件类型把当前值格式化为行内显示文本
// Format the current value into the row's inline display text per control type
std::string FormatItemValueText(const RegisteredItem& item) {
    switch (item.control_type) {
        // 开关：本地化 ON/OFF
        // Toggle: localized ON/OFF
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_REORDER_ITEM:
            return item.current_value.bool_val
                       ? I18nManager::Instance().GetText("cmm_val_on", "ON")
                       : I18nManager::Instance().GetText("cmm_val_off", "OFF");
        // 下拉：取选项文案，下标越界时显示原始数值
        // Dropdown: option text, raw index when out of range
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON: {
            const int idx = item.current_value.int_val;
            if (idx >= 0 && static_cast<std::size_t>(idx) < item.options.size()) {
                return item.options[static_cast<std::size_t>(idx)];
            }
            return std::to_string(idx);
        }
        // 滑杆/数字：整数用 %d，浮点默认 %.2f，可自定义格式串
        // Slider/number: %d for integers, %.2f default for floats, optional custom format string
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER: {
            char buf[64]{};
            // 格式串按 is_integer 校验过，参数类型必须跟随 is_integer，而不是值的类型标签。
            // The format was validated against is_integer, so the argument type follows is_integer, not the value's type tag.
            if (item.is_integer) {
                const int v = (item.current_value.type == CRIMSON_VALUE_INT)
                                  ? item.current_value.int_val
                                  : static_cast<int>(std::lround(item.current_value.float_val));
                std::snprintf(buf, sizeof(buf), item.value_format.empty() ? "%d" : item.value_format.c_str(), v);
            } else {
                const double v = (item.current_value.type == CRIMSON_VALUE_INT)
                                     ? static_cast<double>(item.current_value.int_val)
                                     : static_cast<double>(item.current_value.float_val);
                std::snprintf(buf, sizeof(buf), item.value_format.empty() ? "%.2f" : item.value_format.c_str(), v);
            }
            return buf;
        }
        // 按钮：自定义文案，缺省为本地化“Run”
        // Button: custom text, localized "Run" when empty
        case CRIMSON_CONTROL_BUTTON:
            return item.button_text.empty()
                       ? I18nManager::Instance().GetText("cmm_btn_trigger", "Run")
                       : item.button_text;
        case CRIMSON_CONTROL_COLOR_RGB:
        case CRIMSON_CONTROL_COLOR:
            return ModRegistry::FormatItemValue(item);
        // 按键绑定：复用按键显示格式化
        // Keybind: reuse keybind display formatting
        case CRIMSON_CONTROL_KEYBIND:
        case CRIMSON_CONTROL_GAMEPAD_BIND:
            return FormatKeybindDisplay(item.current_value.str_val, item.control_type == CRIMSON_CONTROL_GAMEPAD_BIND);
        // 文本：直接返回字符串
        // Text: return the raw string
        case CRIMSON_CONTROL_TEXT:
        case CRIMSON_CONTROL_MULTILINE_TEXT:
            return item.current_value.str_val;
        // 日期：空值时用默认占位
        // Date: default placeholder when empty
        case CRIMSON_CONTROL_DATE:
            return item.current_value.str_val.empty() ? "2026-01-01" : item.current_value.str_val;
        // 时间：空值时用默认占位
        // Time: default placeholder when empty
        case CRIMSON_CONTROL_TIME:
            return item.current_value.str_val.empty() ? "12:00:00" : item.current_value.str_val;
        // 长文本/自定义行/表格：正文由行内直接渲染，这里返回空
        // Long text / custom row / table: body is rendered directly in the row, return empty here
        case CRIMSON_CONTROL_LONG_TEXT:
        case CRIMSON_CONTROL_CUSTOM_ROW:
        case CRIMSON_CONTROL_TABLE:
            return {};
        // 多选组统一显示本地化计数，避免文字长度和语言影响摘要格式。
        // Use a localized count consistently so label length and language do not change the summary format.
        case CRIMSON_CONTROL_MULTI_SELECT: {
            const std::uint32_t mask = static_cast<std::uint32_t>(item.current_value.int_val);
            std::size_t count = 0;
            for (std::size_t i = 0; i < item.options.size() && i < 32u; ++i) {
                if ((mask & (1u << i)) != 0u) {
                    ++count;
                }
            }
            return I18nManager::Instance().GetText("cmm_val_selected_count", "Selected: ") + std::to_string(count);
        }
        // 范围双滑块：格式化为 "low ~ high"
        // Range slider: format as "low ~ high"
        case CRIMSON_CONTROL_RANGE_SLIDER: {
            float lo = item.min_value;
            float hi = item.max_value;
            crimson::ParseRangeValue(item.current_value.str_val, lo, hi);
            char buf[64]{};
            if (item.is_integer) {
                std::snprintf(buf, sizeof(buf), "%d ~ %d",
                              static_cast<int>(std::lround(lo)), static_cast<int>(std::lround(hi)));
            } else {
                std::snprintf(buf, sizeof(buf), "%.2f ~ %.2f", lo, hi);
            }
            return buf;
        }
        // 进度条：优先显示自定义填充文本，否则显示百分比
        // Progress bar: prefer custom overlay_text, else percentage
        case CRIMSON_CONTROL_PROGRESS_BAR: {
            if (!item.overlay_text.empty()) return item.overlay_text;
            const float span = std::max(0.0001f, item.max_value - item.min_value);
            const float ratio = std::clamp((item.current_value.float_val - item.min_value) / span, 0.0f, 1.0f);
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(ratio * 100.0f)));
            return buf;
        }
        // 状态徽章：优先显示 overlay_text，其次 current_value.str_val
        // Status badge: prefer overlay_text, else current_value.str_val
        case CRIMSON_CONTROL_STATUS_BADGE:
            return !item.overlay_text.empty() ? item.overlay_text : item.current_value.str_val;
        // 文件路径：直接返回当前路径字符串
        // File path: return the current path string directly
        case CRIMSON_CONTROL_FONT:
            return ModRegistry::FormatItemValue(item);
        case CRIMSON_CONTROL_FILE_PATH:
            return item.current_value.str_val;
    }
    // 未覆盖的控件类型交给注册表默认格式化
    // Control types not handled above defer to the registry's default formatter
    return ModRegistry::FormatItemValue(item);
}

// 重建两级导航的页签与行快照；langCode 用于按需加载本地化数据
// Rebuild the tab and row snapshots of the two-level navigation; langCode drives lazy localized loading
void UiModel::Rebuild(const std::string& langCode) {
    auto& registry = ModRegistry::Instance();
    // 滚动只改变位置；先原位比较版本及展开状态，命中时不复制字符串和三个哈希集合。
    // Scrolling changes positions only; compare revision and expanded state in place so cache hits copy no strings or hash sets.
    const auto revision = registry.GetRevision();
    // 返回列表的过渡帧：上一版构建仍处于详情页而当前已回到列表，用于按稳定 mod_id 找回真正的焦点行
    // Transition frame back to the list: the previous build was still the detail page while we are back
    // at the list now; used to re-find the true focus row by stable mod_id
    const bool returningToList = lastBuild.detail && !inDetail;
    if (lastBuild.revision == revision && lastBuild.language == langCode && lastBuild.mod == activeModId &&
        lastBuild.query == search.query && lastBuild.tab == activeTabIndex && lastBuild.detail == inDetail &&
        lastBuild.searching == search.active && lastBuild.radialSelection == radialSelection && lastBuild.colors == expandedColors &&
        lastBuild.multi == expandedMultiSelects && lastBuild.sections == toggledSections) return;
    const std::string previousTab = inDetail && activeTabIndex < tabs.size() && tabs[activeTabIndex].mod_id == activeModId
        ? tabs[activeTabIndex].tab_key : std::string();
    // 内容替换按稳定身份保留焦点；列表项消失时回到新页面顶部，避免旧行号落入编辑表单末尾。
    // Preserve focus by stable identity across content replacement; a removed list entry returns to the new page top instead of an old editor row index.
    struct RestoreFocus {
        UiModel& model;
        bool active = false;
        std::string mod, tab, key, sectionTitle;
        RowKind kind{};
        std::uint8_t sub = 0;
        ~RestoreFocus() {
            if (!active) return;
            const bool sameTab = !model.inDetail || (model.activeTabIndex < model.tabs.size() && model.tabs[model.activeTabIndex].tab_key == tab);
            const auto found = std::find_if(model.rows.begin(), model.rows.end(), [&](const auto& row) {
                return sameTab && row.mod_id == mod && row.item.key == key && row.kind == kind && row.sub_index == sub &&
                    (kind != RowKind::Section || row.title_utf8 == sectionTitle);
            });
            if (found == model.rows.end()) {
                model.selectedRowIndex = 0;
                model.scrollOffset = model.targetScrollOffset = 0;
            } else model.selectedRowIndex = static_cast<std::size_t>(found - model.rows.begin());
            model.EnsureValidFocus(1);
        }
    } restore{*this};
    if (lastBuild.mod == activeModId && lastBuild.tab == activeTabIndex && lastBuild.detail == inDetail &&
        selectedRowIndex < rows.size()) {
        const auto& selected = rows[selectedRowIndex];
        restore.active = true;
        restore.mod = selected.mod_id; restore.tab = previousTab; restore.key = selected.item.key;
        restore.kind = selected.kind; restore.sub = selected.sub_index; restore.sectionTitle = selected.title_utf8;
    }
    // 编辑、录制与拖拽目标同样按稳定身份重新定位；目标消失时置空，由控制器取消对应操作。
    // Editing, capture and drag targets are re-resolved by stable identity too; a vanished target is cleared so the controller cancels it.
    struct RestoreRowTargets {
        UiModel& model;
        struct Target {
            std::size_t* index = nullptr;
            bool active = false;
            std::string mod, tab, key;
            RowKind kind{};
            std::uint8_t sub = 0;
        } targets[3];
        static std::string TabKey(const UiModel& m, const DisplayRow& row) {
            return m.inDetail && row.tab_index < m.tabs.size() ? m.tabs[row.tab_index].tab_key : std::string();
        }
        void Capture(Target& t, std::size_t& index) {
            t.index = &index;
            if (index >= model.rows.size()) return;
            const auto& row = model.rows[index];
            t.active = true;
            t.mod = row.mod_id; t.tab = TabKey(model, row); t.key = row.item.key;
            t.kind = row.kind; t.sub = row.sub_index;
        }
        ~RestoreRowTargets() {
            for (auto& t : targets) {
                if (!t.active) continue;
                const auto found = std::find_if(model.rows.begin(), model.rows.end(), [&](const DisplayRow& row) {
                    return row.mod_id == t.mod && row.item.key == t.key && row.kind == t.kind && row.sub_index == t.sub &&
                        TabKey(model, row) == t.tab;
                });
                *t.index = found == model.rows.end() ? SIZE_MAX : static_cast<std::size_t>(found - model.rows.begin());
            }
            if (model.draggedRowIndex == SIZE_MAX) model.isDraggingSlider = false;
        }
    } rowTargets{*this};
    rowTargets.Capture(rowTargets.targets[0], editingRowIndex);
    rowTargets.Capture(rowTargets.targets[1], capturingRowIndex);
    rowTargets.Capture(rowTargets.targets[2], draggedRowIndex);
    lastBuild = {revision, langCode, activeModId, search.query, activeTabIndex,
                 inDetail, search.active, radialSelection, expandedColors, expandedMultiSelects, toggledSections};
    tabs.clear();
    // 保留旧行，仅用于在内容不变时沿用表格的逐行测量结果。
    // Keep the old rows only to reuse per-line table measurements when the content is unchanged.
    auto previousRows = std::move(rows);
    rows.clear();
    tabActions.clear();
    tabManaged = false;
    activeModVersion.clear();
    if (!inDetail) {
        // 列表态：确保模组列表元信息已加载
        // List view: ensure mod list metadata is loaded
        registry.EnsureModListInfoLoaded(langCode);
    }

    // 列表只需元信息；详情页另行只拷贝当前模组，避免每次修订都深拷贝所有模组的表格内容。
    // The list needs only metadata; the detail page copies just the active mod, so a revision no longer deep-copies every mod's tables.
    auto mods = registry.GetModListSnapshot();
    // 没有任何已注册模组：退回列表态并复位焦点
    // No registered mods: fall back to list view and reset focus
    if (mods.empty()) {
        inDetail = false;
        selectedRowIndex = 0;
        return;
    }

    // 详情态下按 activeModId 查找当前模组下标
    // In detail view, locate the current mod index by activeModId
    std::size_t activeIdx = SIZE_MAX;
    if (inDetail) {
        for (std::size_t i = 0; i < mods.size(); ++i) {
            if (mods[i].mod_id == activeModId) {
                activeIdx = i;
                break;
            }
        }
        // 被玩家禁用的模组不显示设置页，与已不存在的模组一样回到列表。
        // A mod disabled by the player shows no settings pages and returns to the list like a missing mod.
        if (activeIdx != SIZE_MAX && !mods[activeIdx].enabled) activeIdx = SIZE_MAX;
        // 目标模组已不存在：退出详情态
        // Target mod no longer exists: leave detail view
        if (activeIdx == SIZE_MAX) {
            inDetail = false;
            activeModId.clear();
        }
    }

    if (!inDetail) {
        // Level 1：顶部页签栏显示“模组菜单”单一页签，下方列出已注册模组
        // Level 1: the top tab bar shows a single "Mod Menu" tab, with all registered mods listed below
        TabItem rootTab;
        rootTab.display_title = I18nManager::Instance().GetText("cmm_tab_mod_menu", "Mod Menu");
        tabs.push_back(std::move(rootTab));
        activeTabIndex = 0;

        // 宿主固定置顶，其余原生模组按显示名称自然排序（0-9 在 A-Z 前，不区分大小写）；
        // 来自 INI 桥接的模组（mod_id 以 "ini_" 开头）统一排在末尾“从 INI 生成”分组标题下。
        // 保留注册表索引 row.mod_index，避免点选后打开错误模组。
        // Pin the host first, sort remaining native mods naturally by display name (0-9 before A-Z, case-insensitive),
        // and place INI-bridge mods (mod_id starting with "ini_") at the bottom under the "Generated from INI" header.
        // Keep registry index row.mod_index so selection opens the right mod.
        auto isIniMod = [](const RegisteredMod& mod) {
            return mod.mod_id.rfind("ini_", 0) == 0;
        };
        auto sortModIndices = [&](std::vector<std::size_t>& indices, std::size_t beginOffset) {
            std::stable_sort(indices.begin() + static_cast<std::ptrdiff_t>(beginOffset), indices.end(),
                             [&](std::size_t leftIdx, std::size_t rightIdx) {
                                 const auto& leftMod = mods[leftIdx];
                                 const auto& rightMod = mods[rightIdx];
                                 const int cmp = CompareModNamesNatural(
                                     ResolveModDisplayName(leftMod), ResolveModDisplayName(rightMod));
                                 if (cmp != 0) return cmp < 0;
                                 return CompareModNamesNatural(leftMod.mod_id, rightMod.mod_id) < 0;
                             });
        };

        std::vector<std::size_t> nativeOrder;
        std::vector<std::size_t> iniOrder;
        nativeOrder.reserve(mods.size());
        const auto host = std::find_if(mods.begin(), mods.end(), [](const auto& mod) { return mod.mod_id == "CrimsonModMenu"; });
        if (host != mods.end()) nativeOrder.push_back(static_cast<std::size_t>(host - mods.begin()));
        const std::size_t nativeSortBegin = nativeOrder.size();
        for (std::size_t mi = 0; mi < mods.size(); ++mi) {
            if (mods[mi].mod_id == "CrimsonModMenu") continue;
            if (isIniMod(mods[mi])) iniOrder.push_back(mi);
            else nativeOrder.push_back(mi);
        }
        sortModIndices(nativeOrder, nativeSortBegin);
        sortModIndices(iniOrder, 0);

        auto appendModHeaderRow = [&](std::size_t mi) {
            const auto& mod = mods[mi];
            const std::string displayName(ResolveModDisplayName(mod));
            DisplayRow row;
            row.kind = RowKind::ModHeader;
            row.mod_id = mod.mod_id;
            row.mod_index = mi;
            row.title_utf8 = displayName;
            row.desc_utf8 = mod.mod_description;
            if (!mod.mod_version.empty()) row.subtitle_utf8 = "v" + mod.mod_version;
            if (!mod.mod_author.empty()) {
                if (!row.subtitle_utf8.empty()) row.subtitle_utf8 += "  |  ";
                row.subtitle_utf8 += mod.mod_author;
            }
            row.mod_disabled = !mod.enabled;
            row.mod_restart_pending = ModRegistry::CanDisableMod(mod.mod_id) &&
                HostConfigStore::Instance().IsModEnabled(mod.mod_id) != mod.enabled;
            row.row_height = Layout::kRowHeight;
            rows.push_back(std::move(row));
        };

        // 每个模组一行：名称 + 描述，副标题为版本号与作者
        // One row per mod: name + description, subtitle with version and author
        for (const auto mi : nativeOrder) {
            appendModHeaderRow(mi);
        }

        if (!iniOrder.empty()) {
            // 在原生模组之后添加“从 INI 生成”分组标题行，外观与设置页分组标题一致
            // Append the "Generated from INI" section header row after native mods, matching setting section headers
            DisplayRow iniHeader;
            iniHeader.kind = RowKind::Section;
            iniHeader.section_key = "cmm_ini_section_mods";
            iniHeader.title_utf8 = I18nManager::Instance().GetText("cmm_ini_section_mods", "Generated from INI");
            iniHeader.collapsible = false;
            iniHeader.expanded = true;
            iniHeader.row_height = Layout::kRowHeight;
            rows.push_back(std::move(iniHeader));

            for (const auto mi : iniOrder) {
                appendModHeaderRow(mi);
            }
        }

        std::vector<std::size_t> modOrder;
        modOrder.reserve(nativeOrder.size() + iniOrder.size());
        modOrder.insert(modOrder.end(), nativeOrder.begin(), nativeOrder.end());
        modOrder.insert(modOrder.end(), iniOrder.begin(), iniOrder.end());

        // 若搜索弹窗激活，在独立结果列表中按关键词过滤模组
        // When the search modal is active, populate its dedicated result list with matching mods
        if (search.active) {
            search.results.clear();
            for (const auto mi : modOrder) {
                const auto& mod = mods[mi];
                const std::string displayName(ResolveModDisplayName(mod));
                if (!search.query.empty() &&
                    !ContainsCaseInsensitive(displayName, search.query) &&
                    !ContainsCaseInsensitive(mod.mod_id, search.query) &&
                    !ContainsCaseInsensitive(mod.mod_author, search.query) &&
                    !ContainsCaseInsensitive(mod.mod_description, search.query)) {
                    continue;
                }
                SearchResultEntry re{};
                re.title_utf8 = displayName;
                re.subtitle_utf8 = mod.mod_author.empty() ? mod.mod_id : mod.mod_author;
                re.mod_id = mod.mod_id;
                re.mod_index = mi;
                search.results.push_back(std::move(re));
            }
            if (search.selectedResult >= search.results.size()) search.selectedResult = 0;
        }
        // 返回列表时按稳定的 mod_id 找回真正的显示行下标；搜索结果下标是过滤后的下标，不得直接当作自然排序的列表行下标
        // When returning to the list, re-find the true display row index by stable mod_id; a filtered
        // search-result index must never be reused directly as a natural-order list row index
        if (returningToList && !activeModId.empty()) {
            const auto focusRow = std::find_if(rows.begin(), rows.end(), [&](const DisplayRow& row) {
                return row.kind == RowKind::ModHeader && row.mod_id == activeModId;
            });
            if (focusRow != rows.end()) selectedRowIndex = static_cast<std::size_t>(focusRow - rows.begin());
        }
        // 重建后把焦点修正到第一个可聚焦行
        // After rebuild, move focus to the first focusable row
        EnsureValidFocus(1);
        return;
    }

    // Level 2：模组详情页 —— 按需请求页签列表与当前激活页签内容
    // Level 2: mod detail page — lazily request the tab list and the active tab's content
    // 模组回调可能注销模组或改变列表；每次重新取快照后按 mod_id 重新定位，不沿用旧下标。
    // Mod callbacks may unregister mods or reorder the list; re-locate by mod_id after every re-snapshot instead of reusing the old index.
    RegisteredMod active;
    std::uint64_t snapshotRevision = 0;
    const auto resnapshot = [&] {
        snapshotRevision = registry.GetRevision();
        if (!registry.GetModSnapshot(activeModId, activeIdx, active)) {
            inDetail = false;
            activeModId.clear();
            return false;
        }
        return true;
    };
    registry.EnsureModTabsLoaded(activeIdx, langCode);
    if (!resnapshot()) return;
    // 功能开关改变页签列表时按稳定键保留当前页；被隐藏的页回到首个可用页。
    // Preserve the current tab by stable key when feature switches change tabs; a hidden tab returns to the first available tab.
    if (!previousTab.empty()) {
        const auto& currentTabs = active.tabs;
        const auto found = std::find_if(currentTabs.begin(), currentTabs.end(), [&](const auto& tab) { return tab.key == previousTab; });
        activeTabIndex = found == currentTabs.end() ? 0 : static_cast<std::size_t>(found - currentTabs.begin());
    }
    if (activeTabIndex >= active.tabs.size()) activeTabIndex = 0;
    const auto visibleItem = [&](const RegisteredItem& item) {
        return radialSelection ? !item.hidden && IsRadialControlSupported(item) && !(item.radial_flags & CRIMSON_RADIAL_HIDE)
                               : IsItemVisibleInMenu(item);
    };
    const bool hasSearchQuery = false;
    if (!active.tabs.empty()) {
        if (search.active) {
            // 搜索弹窗打开时加载当前模组所有页签以构建跨页签搜索结果，但不扰动主列表
            // When the search modal is open, load all tabs to populate cross-tab search results without altering the main list
            for (std::size_t ti = 0; ti < active.tabs.size(); ++ti) {
                if (!active.tabs[ti].is_homepage) {
                    registry.EnsureTabContentLoaded(activeIdx, ti, langCode);
                    // 模组回调可能注销模组或改变列表；每次加载后立即检查修订并按 mod_id 重新定位，身份变化时中止整个构建
                    // Mod callbacks may unregister mods or change the list; check the revision after every load
                    // and re-locate by mod_id, aborting the whole build when the identity changed
                    if (registry.GetRevision() != snapshotRevision && !resnapshot()) return;
                }
            }
            search.results.clear();
            const auto& smod = active;
            for (std::size_t ti = 0; ti < smod.tabs.size(); ++ti) {
                const auto& stab = smod.tabs[ti];
                if (stab.is_homepage) continue;
                const std::string tabTitle = !stab.title.empty() ? stab.title : stab.key;
                for (const auto& ssec : stab.sections) {
                    if (ssec.hidden) continue;
                    const bool secMatch = !search.query.empty() && ContainsCaseInsensitive(ssec.title, search.query);
                    for (const auto& sitem : ssec.items) {
                        if (!visibleItem(sitem)) continue;
                        const std::string itTitle = !sitem.title.empty() ? sitem.title : sitem.key;
                        if (!search.query.empty() && !secMatch &&
                            !ContainsCaseInsensitive(itTitle, search.query) &&
                            !ContainsCaseInsensitive(sitem.key, search.query) &&
                            !ContainsCaseInsensitive(sitem.description, search.query)) {
                            continue;
                        }
                        SearchResultEntry re{};
                        re.title_utf8 = itTitle;
                        re.subtitle_utf8 = tabTitle;
                        re.mod_id = smod.mod_id;
                        re.mod_index = activeIdx;
                        re.tab_index = ti;
                        re.item_key = sitem.key;
                        search.results.push_back(std::move(re));
                        if (search.results.size() >= 120u) break;
                    }
                    if (search.results.size() >= 120u) break;
                }
                if (search.results.size() >= 120u) break;
            }
            if (search.selectedResult >= search.results.size()) search.selectedResult = 0;
        } else {
            registry.EnsureTabContentLoaded(activeIdx, activeTabIndex, langCode);
            if (registry.GetRevision() != snapshotRevision && !resnapshot()) return;
        }
    }

    const auto& mod = active;
    activeModIndex = activeIdx;
    activeModName = !mod.mod_name.empty() ? mod.mod_name : mod.fallback_name;
    if (activeModName.empty()) activeModName = mod.mod_id;
    activeModVersion = mod.mod_version;

    // 详情页顶部页签一一对应模组的各 tab
    // Detail-page tabs mirror the mod's tabs one to one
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
    tabManaged = mod.managed_tabs.contains(activeTab.key);
    if (const auto found = mod.tab_actions.find(activeTab.key); found != mod.tab_actions.end()) tabActions = found->second;
    // 首页 tab：单个长文本行展示标题与摘要（无搜索词时展示）
    // Homepage tab: one long-text row with title and summary (shown when no search query is active)
    if (!hasSearchQuery && activeTab.is_homepage) {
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
        // 估算换行数计算行高：显式换行 + 每 84 字符折一行
        // Estimate row height from line count: explicit newlines plus one wrap per 84 chars
        int lines = 2;
        for (char c : hrow.desc_utf8) {
            if (c == '\n') ++lines;
        }
        // 每行约 84 字符
        // ~84 characters per row
        lines += static_cast<int>(hrow.desc_utf8.size() / 84u);
        hrow.row_height = std::clamp(64.0f + static_cast<float>(lines) * 26.0f, 120.0f, 520.0f);
        rows.push_back(std::move(hrow));
        // 重建后把焦点修正到第一个可聚焦行
        // After rebuild, move focus to the first focusable row
        EnsureValidFocus(1);
        return;
    }

    // 构建需要遍历的页签索引列表：普通模式仅当前页签，搜索模式遍历全部非首页页签
    // Build list of tab indices to walk: active tab in normal mode, all non-homepage tabs in search mode
    std::vector<std::size_t> tabIndices;
    if (hasSearchQuery) {
        for (std::size_t ti = 0; ti < mod.tabs.size(); ++ti) {
            if (!mod.tabs[ti].is_homepage) tabIndices.push_back(ti);
        }
    } else {
        tabIndices.push_back(activeTabIndex);
    }

    // 依次展开各分节：先发分节标题行，再发该分节下的控件行
    // Walk sections in order: emit the section header row, then each item row under it
    for (std::size_t ti : tabIndices) {
        const auto& curTab = mod.tabs[ti];
        const std::string tabDisplayName = !curTab.title.empty() ? curTab.title : curTab.key;
        for (std::size_t si = 0; si < curTab.sections.size(); ++si) {
            const auto& sec = curTab.sections[si];
            if (sec.hidden) continue;
            if (std::none_of(sec.items.begin(), sec.items.end(), visibleItem)) continue;
            const bool secMatched = hasSearchQuery && ContainsCaseInsensitive(sec.title, search.query);
            const std::string secStateKey = mod.mod_id + ":" + curTab.key + ":" + sec.key;
            const bool isCollapsed = sec.collapsible && !hasSearchQuery &&
                (toggledSections.contains(secStateKey) ? !sec.default_collapsed : sec.default_collapsed);
            if (!hasSearchQuery && !sec.title.empty()) {
                DisplayRow srow;
                srow.kind = RowKind::Section;
                srow.mod_id = mod.mod_id;
                srow.mod_index = activeIdx;
                srow.tab_index = ti;
                srow.sec_index = si;
                srow.tab_key = curTab.key;
                srow.section_key = sec.key;
                srow.title_utf8 = sec.title;
                srow.collapsible = sec.collapsible;
                srow.expanded = !isCollapsed;
                srow.row_height = Layout::kRowHeight;
                rows.push_back(std::move(srow));
            }
            if (isCollapsed) continue;

            for (std::size_t ii = 0; ii < sec.items.size(); ++ii) {
                const auto& item = sec.items[ii];
                if (!visibleItem(item)) continue;
                // [GameHTML] settingsview.html:411-416 SubCategoryItem #SubCategoryText：长文本允许只由分组提供标题，显式空标题不得回退为内部键名。
                // [GameHTML] settingsview.html:411-416 SubCategoryItem #SubCategoryText: long text may use only the section heading; an explicitly empty title must not fall back to an internal key.
                const std::string rawTitle = (item.control_type == CRIMSON_CONTROL_LONG_TEXT || !item.title.empty())
                    ? item.title : item.key;
                if (hasSearchQuery && !secMatched &&
                    !ContainsCaseInsensitive(rawTitle, search.query) &&
                    !ContainsCaseInsensitive(item.key, search.query) &&
                    !ContainsCaseInsensitive(item.description, search.query)) {
                    continue;
                }
                DisplayRow row;
                row.mod_id = mod.mod_id;
                row.mod_index = activeIdx;
                row.tab_index = ti;
                row.sec_index = si;
                row.item_index = ii;
                row.item = item;
                row.title_utf8 = (hasSearchQuery && mod.tabs.size() > 1u)
                    ? ("[" + tabDisplayName + "] " + rawTitle)
                    : rawTitle;
                row.desc_utf8 = item.description;
                row.row_height = Layout::kRowHeight;

            // 当前值与默认值逐类型比较，标记“已修改”
            // Compare current vs default value per type to flag "modified"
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

            // 按控件类型决定行类型与高度
            // Map control type to row kind and height
            switch (item.control_type) {
                case CRIMSON_CONTROL_TOGGLE:      row.kind = RowKind::Toggle; break;
                case CRIMSON_CONTROL_SLIDER:      row.kind = RowKind::Slider; break;
                case CRIMSON_CONTROL_NUMBER:      row.kind = RowKind::Number; break;
                case CRIMSON_CONTROL_DROPDOWN:    row.kind = RowKind::Dropdown; break;
                // 枚举独立显示，不再在行内嵌丑陋按钮
                // Enums render as a standalone dropdown; no ugly inline button in the row
                case CRIMSON_CONTROL_ENUM_BUTTON: row.kind = RowKind::Dropdown; break;
                case CRIMSON_CONTROL_BUTTON:      row.kind = RowKind::Button; break;
                case CRIMSON_CONTROL_EMPTY_ROW:   row.kind = RowKind::EmptyRow; break;
                case CRIMSON_CONTROL_REORDER_ITEM: {
                    row.kind = RowKind::ReorderItem;
                    row.order_index = item.order_index;
                    row.order_total = item.order_total;
                    break;
                }
                case CRIMSON_CONTROL_KEYBIND:      row.kind = RowKind::Keybind; break;
                case CRIMSON_CONTROL_GAMEPAD_BIND: row.kind = RowKind::GamepadBind; break;
                case CRIMSON_CONTROL_TEXT: {
                    row.kind = RowKind::Text;
                    // 超过 128 字符或含换行时标记为多行文本（列表中仍保持标准 53px 单行 "..." 预览，点击弹出多行编辑弹窗）
                    // Flag as multiline when over 128 chars or containing a newline (list stays standard 53px single-line "..." preview; activating opens the multiline editor modal)
                    const bool hasNewline = item.current_value.str_val.find('\n') != std::string::npos;
                    row.is_multiline_text = (item.max_length > 128u) || hasNewline;
                    break;
                }
                case CRIMSON_CONTROL_MULTILINE_TEXT:
                    row.kind = RowKind::Text;
                    row.is_multiline_text = true;
                    break;
                case CRIMSON_CONTROL_DATE:        row.kind = RowKind::Date; break;
                case CRIMSON_CONTROL_TIME:        row.kind = RowKind::Time; break;
                case CRIMSON_CONTROL_COLOR:
                case CRIMSON_CONTROL_COLOR_RGB:   row.kind = RowKind::ColorHeader; break;
                case CRIMSON_CONTROL_LONG_TEXT: {
                    row.kind = RowKind::LongText;
                    // 长文本同样按换行数估算高度，支持超长文本（如开源许可协议）在视口内平滑滚动
                    // Long text also estimates height from line count, supporting long text (such as open-source licenses) to scroll smoothly
                    int lines = 2;
                    for (char c : row.desc_utf8) {
                        if (c == '\n') ++lines;
                    }
                    lines += static_cast<int>(row.desc_utf8.size() / 84u);
                    row.row_height = std::clamp(48.0f + static_cast<float>(lines) * 26.0f, 96.0f, 4000.0f);
                    // 附加图表时按声明的标准行数确定高度，说明文本只作为旧宿主的回退内容。
                    // An attached chart sets the height from its declared standard rows; the description is only an older host's fallback.
                    row.chart = ChartStore::Instance().Find(mod.mod_id, curTab.key, item.key);
                    if (row.chart) {
                        const float rows = static_cast<float>(row.chart->HeightRows());
                        row.row_height = rows * Layout::kRowHeight + (rows - 1.0f) * Layout::kRowGap;
                        row.height_computed = true;
                    }
                    break;
                }
                // 自定义行：高度取控件声明值并夹紧到 [24, 600]
                // Custom row: height from the item's declared value, clamped to [24, 600]
                case CRIMSON_CONTROL_CUSTOM_ROW:
                    row.kind = RowKind::CustomRow;
                    row.row_height = std::clamp(item.custom_height, 24.0f, 600.0f);
                    break;
                case CRIMSON_CONTROL_MULTI_SELECT:
                    row.kind = RowKind::MultiSelectHeader;
                    break;
                case CRIMSON_CONTROL_RANGE_SLIDER:
                    row.kind = RowKind::RangeSlider;
                    break;
                case CRIMSON_CONTROL_PROGRESS_BAR:
                    row.kind = RowKind::ProgressBar;
                    break;
                case CRIMSON_CONTROL_STATUS_BADGE:
                    row.kind = RowKind::StatusBadge;
                    break;
                case CRIMSON_CONTROL_TABLE: {
                    row.kind = RowKind::Table;
                    // [GameCSS] settingsview.css:33,60 .setting-container overflow-y:scroll 与 53px 设置行：按表格全部行计算高度，不另加外框留白或截断数据行。
                    // [GameCSS] settingsview.css:33,60 .setting-container overflow-y:scroll and 53px setting rows: size the complete table without outer-card padding or truncated data rows.
                    const std::uint32_t lines = item.table_row_count +
                        (item.table_headers.empty() ? 0u : 1u);
                    row.row_height = static_cast<float>(std::max(1u, lines)) * Layout::kTableRowHeight;
                    break;
                }
                case CRIMSON_CONTROL_FONT:
                case CRIMSON_CONTROL_FILE_PATH:
                    row.kind = RowKind::FilePath;
                    break;
            }

            // 颜色控件 / 多选复选组：展开时追加子行
            // Color control / multi-select group: append sub-rows when expanded
            const std::string itemExpandKey = mod.mod_id + ":" + item.key;
            const bool colorExpanded = (row.kind == RowKind::ColorHeader) && expandedColors.contains(itemExpandKey);
            const bool multiExpanded = (row.kind == RowKind::MultiSelectHeader) && expandedMultiSelects.contains(itemExpandKey);
            row.expanded = colorExpanded || multiExpanded;
            rows.push_back(row);

            if (multiExpanded) {
                for (std::size_t oi = 0; oi < item.options.size() && oi < 32u; ++oi) {
                    DisplayRow orow;
                    orow.kind = RowKind::MultiSelectOption;
                    orow.mod_id = mod.mod_id;
                    orow.mod_index = activeIdx;
                    orow.tab_index = ti;
                    orow.sec_index = si;
                    orow.item_index = ii;
                    orow.sub_index = static_cast<std::uint8_t>(oi);
                    orow.item = item;
                    // [GameCSS] settingsview.css:69 .setting-checkbox-item-name：复用设置行的 25px 左边距，名称不额外补空格。
                    // [GameCSS] settingsview.css:69 .setting-checkbox-item-name: reuse the setting row's 25px left margin without padding labels with spaces.
                    orow.title_utf8 = item.options[oi];
                    orow.desc_utf8 = row.desc_utf8;
                    orow.row_height = Layout::kRowHeight;
                    rows.push_back(std::move(orow));
                }
            }

            if (colorExpanded) {
                const bool rgbOnly = item.control_type == CRIMSON_CONTROL_COLOR_RGB;
                // 通道行的 i18n 键与回退文案（R/G/B/A）
                // i18n keys and fallback labels for the channel rows (R/G/B/A)
                static constexpr const char* kChKeys[4]      = { "cmm_color_r", "cmm_color_g", "cmm_color_b", "cmm_color_a" };
                static constexpr const char* kChFallbacks[4] = { "  Red (R)", "  Green (G)", "  Blue (B)", "  Alpha (A)" };
                const std::uint8_t channelCount = rgbOnly ? 3 : 4;
                for (std::uint8_t ch = 0; ch < channelCount; ++ch) {
                    DisplayRow crow;
                    crow.kind = RowKind::ColorChannel;
                    crow.mod_id = mod.mod_id;
                    crow.mod_index = activeIdx;
                    crow.tab_index = ti;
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
                hrow.tab_index = ti;
                hrow.sec_index = si;
                hrow.item_index = ii;
                hrow.item = item;
                hrow.title_utf8 = rgbOnly
                    ? I18nManager::Instance().GetText("cmm_color_hex_rgb", "  Hex (#RRGGBB)")
                    : I18nManager::Instance().GetText("cmm_color_hex", "  Hex (#RRGGBBAA)");
                hrow.desc_utf8 = row.desc_utf8;
                hrow.row_height = Layout::kRowHeight;
                rows.push_back(std::move(hrow));
            }
        }
    }
    }
    // 表格内容未变时沿用逐行测量，避免每次修订都从头分帧重新排版而导致滚动跳动。
    // Reuse per-line measurements of unchanged tables so a revision does not restart the multi-frame layout and make scrolling jump.
    for (auto& row : rows) {
        if (row.kind == RowKind::LongText && !row.chart) {
            for (auto& old : previousRows) {
                if (old.kind != row.kind || old.mod_id != row.mod_id || old.tab_index != row.tab_index ||
                    old.item.key != row.item.key || old.title_utf8 != row.title_utf8 || old.desc_utf8 != row.desc_utf8) continue;
                row.long_layout = std::move(old.long_layout);
                row.long_text = std::move(old.long_text);
                row.long_format_revision = old.long_format_revision;
                row.row_height = old.row_height;
                row.height_computed = old.height_computed;
                break;
            }
        }
        if (row.kind != RowKind::Table) continue;
        for (auto& old : previousRows) {
            if (old.kind != RowKind::Table || old.mod_id != row.mod_id || old.tab_index != row.tab_index ||
                old.item.key != row.item.key || old.table_heights.empty()) continue;
            if (old.item.table_column_count == row.item.table_column_count &&
                old.item.table_row_count == row.item.table_row_count &&
                old.item.table_headers == row.item.table_headers && old.item.table_cells == row.item.table_cells) {
                row.table_heights = std::move(old.table_heights);
                row.table_offsets = std::move(old.table_offsets);
                row.table_measured = std::move(old.table_measured);
                row.table_next_measure = old.table_next_measure;
                row.table_width = old.table_width;
                row.table_format_revision = old.table_format_revision;
                row.row_height = old.row_height;
            }
            break;
        }
    }
    // 重建完成：把焦点修正到合法的可聚焦行
    // Rebuild finished: move focus to a valid focusable row
    EnsureValidFocus(1);
}

// 把 selectedRowIndex 修正到最近的可聚焦行；preferDir 决定优先搜索方向（+1 向下，-1 向上）
// Move selectedRowIndex to the nearest focusable row; preferDir picks the search direction (+1 down, -1 up)
void UiModel::EnsureValidFocus(int preferDir) {
    if (rows.empty()) {
        selectedRowIndex = SIZE_MAX;
        return;
    }
    if (selectedRowIndex >= rows.size()) selectedRowIndex = preferDir >= 0 ? 0 : rows.size() - 1;
    if (rows[selectedRowIndex].IsFocusable()) return;

    // 按 preferDir 方向寻找最近的可聚焦行
    // Scan in the preferDir direction for the nearest focusable row
    const int step = preferDir >= 0 ? 1 : -1;
    for (int i = static_cast<int>(selectedRowIndex) + step; i >= 0 && i < static_cast<int>(rows.size()); i += step) {
        if (rows[static_cast<std::size_t>(i)].IsFocusable()) {
            selectedRowIndex = static_cast<std::size_t>(i);
            return;
        }
    }
    for (int i = static_cast<int>(selectedRowIndex) - step; i >= 0 && i < static_cast<int>(rows.size()); i -= step) {
        if (rows[static_cast<std::size_t>(i)].IsFocusable()) {
            selectedRowIndex = static_cast<std::size_t>(i);
            return;
        }
    }
    selectedRowIndex = SIZE_MAX;
}

// [GameHTML] settingsview.html:261 focus-scroll-mode="follow" 与 [GameCSS] settingsview.css:60 的 53px 行高：展示块参与滚动，不成为输入焦点。
// [GameHTML] settingsview.html:261 focus-scroll-mode="follow" and [GameCSS] settingsview.css:60's 53px rows: display blocks participate in scrolling without taking input focus.
void UiModel::MoveFocus(int direction) {
    const int step = direction < 0 ? -1 : 1;
    const float distance = Layout::kRowHeight + Layout::kRowGap;
    const float listH = std::max(100.0f, visibleListHeight);
    const float maxScroll = std::max(0.0f, totalContentHeight - listH);
    const auto scrollStep = [&] {
        targetScrollOffset = std::clamp(targetScrollOffset + step * distance, 0.0f, maxScroll);
    };
    if (selectedRowIndex >= rows.size()) { scrollStep(); return; }
    float top = 0.0f;
    for (std::size_t i = 0; i < selectedRowIndex; ++i) top += rows[i].row_height + Layout::kRowGap;
    const auto& current = rows[selectedRowIndex];
    const float bottom = top + current.row_height;
    if ((step < 0 && targetScrollOffset > bottom && targetScrollOffset > 0.0f) ||
        (step > 0 && targetScrollOffset + listH < top && targetScrollOffset < maxScroll)) {
        scrollStep();
        return;
    }
    const bool scrollable = current.kind == RowKind::LongText || current.kind == RowKind::Table || current.kind == RowKind::CustomRow;
    if (scrollable && ((step < 0 && targetScrollOffset > std::max(0.0f, top - distance) + 0.5f) ||
        (step > 0 && targetScrollOffset < std::min(maxScroll, bottom + distance - listH) - 0.5f))) {
        scrollStep();
        return;
    }
    bool crossesDisplay = false;
    float candidateTop = top;
    for (int i = static_cast<int>(selectedRowIndex) + step; i >= 0 && i < static_cast<int>(rows.size()); i += step) {
        const auto index = static_cast<std::size_t>(i);
        if (step > 0) candidateTop += rows[index - 1].row_height + Layout::kRowGap;
        else candidateTop -= rows[index].row_height + Layout::kRowGap;
        const auto& candidate = rows[index];
        if (!candidate.IsFocusable()) {
            crossesDisplay = crossesDisplay || candidate.kind == RowKind::CustomRow;
            continue;
        }
        const float candidateBottom = candidateTop + candidate.row_height;
        if (crossesDisplay && ((step > 0 && candidateTop + distance > targetScrollOffset + listH && targetScrollOffset < maxScroll) ||
            (step < 0 && candidateBottom - distance < targetScrollOffset && targetScrollOffset > 0.0f))) {
            scrollStep();
            return;
        }
        selectedRowIndex = index;
        ScrollFocusIntoView();
        return;
    }
    // 先滚完边缘的只读内容，再从另一端寻找可聚焦行。
    // Finish scrolling read-only content at the edge before wrapping to the opposite end.
    if (crossesDisplay && (step > 0 ? targetScrollOffset + Layout::kRowGap < maxScroll : targetScrollOffset > 0.0f)) {
        scrollStep();
        return;
    }

    const auto previous = selectedRowIndex;
    const auto edge = step > 0 ? 0 : rows.size() - 1;
    selectedRowIndex = edge;
    EnsureValidFocus(step);
    if (selectedRowIndex == previous || selectedRowIndex >= rows.size()) {
        scrollStep();
        return;
    }
    targetScrollOffset = step > 0 ? 0.0f : maxScroll;
    if (selectedRowIndex != edge) ScrollFocusIntoView();
    scrollOffset = targetScrollOffset;
}

// 计算让焦点行进入可视区所需的滚动偏移，并夹紧到 [0, maxScroll]
// Compute the scroll offset that brings the focused row into view, clamped to [0, maxScroll]
void UiModel::ScrollFocusIntoView() {
    if (selectedRowIndex >= rows.size()) return;
    float top = 0.0f;
    for (std::size_t i = 0; i < selectedRowIndex; ++i) {
        top += rows[i].row_height + Layout::kRowGap;
    }
    const float bottom = top + rows[selectedRowIndex].row_height;
    // 对齐游戏 focus-scroll-mode="follow"：留出 1 行舒适边距，不贴边截断
    // Match the game's focus-scroll-mode="follow": keep a one-row comfort margin instead of flush truncation
    constexpr float kMargin = Layout::kRowHeight + Layout::kRowGap;
    const float listH = std::max(100.0f, visibleListHeight);
    if (bottom - top > listH) {
        // [GameCSS] itemlist.css: 控件高度超出可视视口时，若当前视口已在控件范围内则保持平滑滚动，否则对齐顶部舒适边距
        // [GameCSS] itemlist.css: When item height exceeds viewport, keep smooth scroll if already within bounds; otherwise align to top margin
        if (targetScrollOffset < top - kMargin || targetScrollOffset > bottom + kMargin - listH) {
            targetScrollOffset = std::max(0.0f, top - kMargin);
        }
    } else {
        if (top - kMargin < targetScrollOffset) {
            targetScrollOffset = std::max(0.0f, top - kMargin);
        } else if (bottom + kMargin > targetScrollOffset + listH) {
            targetScrollOffset = bottom + kMargin - listH;
        }
    }
    const float maxScroll = std::max(0.0f, totalContentHeight - listH);
    targetScrollOffset = std::clamp(targetScrollOffset, 0.0f, maxScroll);
}

// 设置状态横幅文本，3 秒后自动过期
// Set the status banner text; it expires automatically after 3 seconds
void UiModel::SetStatusBanner(const std::string& text) {
    statusBanner = text;
    statusBannerExpireTick = GetTickCount64() + 3000;
}

} // namespace cmm::ui
