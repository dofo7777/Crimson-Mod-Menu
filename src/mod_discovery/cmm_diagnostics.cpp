// 诊断快照、纯文本报告与宿主诊断页内容；模组回调与注册表锁互不嵌套。
// Diagnostics snapshot, plain-text report and host diagnostics page content; mod callbacks never nest inside the registry lock.
#include "cmm_diagnostics.h"
#include "crimson_mod_menu_helpers.hpp"
#include "crimson_mod_menu_version.h"
#include "../bridge/cmm_i18n.h"
#include "../overlay/cmm_overlay_input.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <format>

namespace cmm {

std::vector<ModDiagnosticsInfo> ModRegistry::GetDiagnosticsSnapshot() const {
    std::vector<ModDiagnosticsInfo> result;
    std::vector<std::shared_ptr<void>> modules;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        result.reserve(m_mods.size());
        modules.reserve(m_mods.size());
        for (const auto& mod : m_mods) {
            auto& info = result.emplace_back();
            info.mod_id = mod.mod_id;
            info.mod_name = mod.mod_name.empty() ? mod.fallback_name : mod.mod_name;
            info.mod_version = mod.mod_version;
            info.mod_author = mod.mod_author;
            info.abi_version = mod.abi_version;
            info.overlay_layers = static_cast<std::size_t>(std::count_if(m_overlay_layers.begin(), m_overlay_layers.end(),
                [&](const RegisteredOverlayLayer& layer) { return layer.mod_id == mod.mod_id; }));
            // 监听表的写入同时持有两把锁，因此这里只持注册表锁即可读取，避免等待正在执行的热键回调。
            // Listener writes hold both locks, so reading under the registry lock alone is safe and never waits on a running hotkey callback.
            info.hotkey_listeners = static_cast<std::size_t>(std::count_if(m_hotkeys.begin(), m_hotkeys.end(),
                [&](const auto& entry) { return entry.second->mod_id == mod.mod_id; }));
            // 只注册叠加层或热键的模组没有注册回调模块，改用这些回调所在的模块。
            // Mods registering only overlays or hotkeys have no registration callback module; use those callbacks' module instead.
            auto module = mod.callbackModule;
            for (const auto& layer : m_overlay_layers)
                if (!module && layer.mod_id == mod.mod_id) module = layer.callbackModule;
            for (const auto& entry : m_hotkeys)
                if (!module && entry.second->mod_id == mod.mod_id) module = entry.second->callback_module;
            modules.push_back(std::move(module));
        }
    }
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (modules[i]) {
            std::array<wchar_t, 4096> path{};
            const DWORD length = GetModuleFileNameW(static_cast<HMODULE>(modules[i].get()), path.data(), static_cast<DWORD>(path.size()));
            if (length > 0 && length < path.size()) {
                const int bytes = WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr);
                if (bytes > 0) {
                    result[i].module_path.resize(static_cast<std::size_t>(bytes));
                    WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(length), result[i].module_path.data(), bytes, nullptr, nullptr);
                }
            }
        }
        GetModCallbackDiagnostics(result[i].mod_id, result[i].callbacks);
    }
    return result;
}

ModHealth ClassifyModHealth(const ModCallbackDiagnostics& stats) {
    if (stats.disabled) return stats.running ? ModHealth::DisabledRunning : ModHealth::Disabled;
    return stats.exceptions ? ModHealth::Exceptions : ModHealth::Ok;
}

namespace {

std::string Milliseconds(std::uint64_t micros) {
    // 不足 0.01 毫秒的非零耗时不显示为 0.00，避免误读为未计时。
    // Nonzero durations below 0.01 ms are not shown as 0.00 so they do not read as unmeasured.
    if (micros && micros < 10) return "<0.01";
    return std::format("{:.2f}", static_cast<double>(micros) / 1000.0);
}

std::string AverageMilliseconds(std::uint64_t totalMicros, std::uint64_t calls) {
    return calls ? Milliseconds(totalMicros / calls) : std::string("-");
}

// 常见 SEH 代码的名称；未知代码只显示十六进制。
// Names of common SEH codes; unknown codes show only the hexadecimal value.
const char* ExceptionName(std::uint32_t code) {
    switch (code) {
        case 0xC0000005u: return "EXCEPTION_ACCESS_VIOLATION";
        case 0xC0000006u: return "EXCEPTION_IN_PAGE_ERROR";
        case 0xC0000008u: return "EXCEPTION_INVALID_HANDLE";
        case 0xC000001Du: return "EXCEPTION_ILLEGAL_INSTRUCTION";
        case 0xC000008Cu: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
        case 0xC000008Eu: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
        case 0xC0000094u: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
        case 0xC0000096u: return "EXCEPTION_PRIV_INSTRUCTION";
        case 0xC00000FDu: return "EXCEPTION_STACK_OVERFLOW";
        case 0xC0000374u: return "STATUS_HEAP_CORRUPTION";
        case 0x80000003u: return "EXCEPTION_BREAKPOINT";
        case 0xE06D7363u: return "C++ exception";
        default: return nullptr;
    }
}

std::string ExceptionText(std::uint32_t code) {
    const char* name = ExceptionName(code);
    return name ? std::format("0x{:08X} {}", code, name) : std::format("0x{:08X}", code);
}

std::string LocalClock(std::uint64_t systemTime) {
    if (!systemTime) return "--:--:--";
    FILETIME utc{static_cast<DWORD>(systemTime), static_cast<DWORD>(systemTime >> 32)};
    FILETIME local{};
    SYSTEMTIME time{};
    if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &time)) return "--:--:--";
    return std::format("{:02}:{:02}:{:02}", time.wHour, time.wMinute, time.wSecond);
}

const char* HealthName(ModHealth health) {
    switch (health) {
        case ModHealth::Exceptions: return "Exceptions caught";
        case ModHealth::Disabled: return "Disabled after timeout";
        case ModHealth::DisabledRunning: return "Disabled after timeout (call still running)";
        default: return "OK";
    }
}

std::atomic<int> g_copyState{0};
std::atomic<std::uint64_t> g_seenGeneration{0};

}

std::string FormatDiagnosticsReport(const std::vector<ModDiagnosticsInfo>& mods, std::uint32_t timeoutMs) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::string out = "Crimson Mod Menu diagnostics report\n";
    out += std::format("Host version: {}\n", CRIMSON_MOD_MENU_VERSION_STRING);
    out += std::format("Generated: {:04}-{:02}-{:02} {:02}:{:02}:{:02} (local time)\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    out += timeoutMs ? std::format("Callback timeout: {} ms\n", timeoutMs) : std::string("Callback timeout: off\n");
    out += std::format("Mods: {}\n", mods.size());
    for (std::size_t i = 0; i < mods.size(); ++i) {
        const auto& mod = mods[i];
        const auto& stats = mod.callbacks;
        out += std::format("\n[{}] {} ({})\n", i + 1, mod.mod_name, mod.mod_id);
        out += std::format("  State: {}\n", HealthName(ClassifyModHealth(stats)));
        if (stats.running && stats.running_ms) out += std::format("  Running call: {} ms so far\n", stats.running_ms);
        out += std::format("  Version: {}  Author: {}  API: ABI v{}\n",
            mod.mod_version.empty() ? "-" : mod.mod_version, mod.mod_author.empty() ? "-" : mod.mod_author, mod.abi_version);
        out += std::format("  Module: {}\n", mod.module_path.empty() ? "-" : mod.module_path);
        out += std::format("  Overlay layers: {}  Hotkey listeners: {}\n", mod.overlay_layers, mod.hotkey_listeners);
        out += std::format("  Calls: {}  Timeouts: {}  Exceptions: {}  Average: {} ms  Slowest: {} ms{}\n",
            stats.calls, stats.timeouts, stats.exceptions, AverageMilliseconds(stats.total_us, stats.calls),
            Milliseconds(stats.slowest_us), stats.slowest_name ? std::format(" ({})", stats.slowest_name) : std::string());
        if (const auto& error = stats.last_error; error.callback) {
            out += error.timeout ?
                std::format("  Last error: {} timed out after {} ms at {}\n", error.callback, error.elapsed_ms, LocalClock(error.system_time)) :
                std::format("  Last error: {} raised {} at {}\n", error.callback, ExceptionText(error.exception_code), LocalClock(error.system_time));
        } else {
            out += "  Last error: none\n";
        }
        if (stats.kind_count) out += "  Callbacks:\n";
        for (std::uint32_t k = 0; k < stats.kind_count; ++k) {
            const auto& kind = stats.kinds[k];
            out += std::format("    {}: calls={} timeouts={} exceptions={} avg_ms={} max_ms={}\n", kind.name, kind.calls,
                kind.timeouts, kind.exceptions, AverageMilliseconds(kind.total_us, kind.calls), Milliseconds(kind.slowest_us));
        }
    }
    return out;
}

namespace {

// 页面数据在同一线程下次构建前保持有效；双端队列追加时不移动已有元素。
// Page data stays valid until the next build on the same thread; deques never move existing elements when appending.
struct DiagnosticsPageStorage {
    std::deque<std::string> text;
    std::deque<std::vector<const char*>> arrays;
    std::vector<CrimsonModSettingItem> items;
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    std::vector<CrimsonModSection> sections;
    std::vector<const char*> sectionKeys, sectionTitles;

    void Clear() {
        text.clear(); arrays.clear(); items.clear(); ranges.clear(); sections.clear();
        sectionKeys.clear(); sectionTitles.clear();
    }
    const char* Keep(std::string value) { return text.emplace_back(std::move(value)).c_str(); }
    void BeginSection(std::string key, std::string title) {
        sectionKeys.push_back(Keep(std::move(key)));
        sectionTitles.push_back(Keep(std::move(title)));
        ranges.emplace_back(items.size(), 0);
    }
    void Add(const CrimsonModSettingItem& item) {
        items.push_back(item);
        ++ranges.back().second;
    }
};

struct Localizer {
    std::string lang;
    std::string operator()(const char* key, const char* fallback) const {
        return I18nManager::Instance().GetTextForLanguage(lang, key, fallback);
    }
};

}

bool BuildDiagnosticsTab(const char* lang_code, CrimsonModTabContent* out) {
    if (!out) return false;
    static thread_local DiagnosticsPageStorage page;
    page.Clear();
    const Localizer t{lang_code ? lang_code : ""};
    const auto mods = ModRegistry::Instance().GetDiagnosticsSnapshot();
    const auto timeoutMs = GetCallbackTimeoutMs();
    std::size_t healthy = 0, faulted = 0, disabled = 0;
    for (const auto& mod : mods) {
        switch (ClassifyModHealth(mod.callbacks)) {
            case ModHealth::Ok: ++healthy; break;
            case ModHealth::Exceptions: ++faulted; break;
            default: ++disabled; break;
        }
    }

    // [GameHTML] settingsview.html:411-416 SubCategoryItem：概览分组沿用原生分组标题，正文与操作使用现有行控件。
    // [GameHTML] settingsview.html:411-416 SubCategoryItem: the overview keeps the native section header; body and actions use existing row controls.
    page.BeginSection("sec_diag_overview", t("cmm_diag_overview", "Overview"));
    const std::string timeoutText = timeoutMs ? std::format("{} ms", timeoutMs) : t("cmm_diag_off", "Off");
    page.Add(crimson::LongText("Diagnostics.Intro", "", page.Keep(std::format("{}\n\n{}: {}\n{}: {}  ·  {}: {}  ·  {}: {}  ·  {}: {}",
        t("cmm_diag_intro", ""), t("cmm_diag_timeout", "Callback timeout"), timeoutText,
        t("cmm_diag_mods", "Mods"), mods.size(), t("cmm_diag_state_ok", "OK"), healthy,
        t("cmm_diag_state_faulted", "Exceptions caught"), faulted, t("cmm_diag_state_disabled", "Disabled after timeout"), disabled))));
    const int copyState = g_copyState.load(std::memory_order_relaxed);
    page.Add(crimson::Button(kDiagnosticsCopyKey, page.Keep(t("cmm_diag_copy_title", "Copy Report")),
        page.Keep(t("cmm_diag_copy_btn", "Copy")),
        page.Keep(copyState == 1 ? t("cmm_diag_copy_ok", "Report copied to the clipboard.") :
                  copyState == 2 ? t("cmm_diag_copy_fail", "The clipboard could not be opened.") :
                  t("cmm_diag_copy_desc", ""))));
    page.Add(crimson::Button(kDiagnosticsRefreshKey, page.Keep(t("cmm_diag_refresh_title", "Refresh")),
        page.Keep(t("cmm_diag_refresh_title", "Refresh")), page.Keep(t("cmm_diag_refresh_desc", ""))));

    const char* headers[] = {
        page.Keep(t("cmm_diag_col_callback", "Callback")), page.Keep(t("cmm_diag_col_calls", "Calls")),
        page.Keep(t("cmm_diag_col_timeouts", "Timeouts")), page.Keep(t("cmm_diag_col_exceptions", "Exceptions")),
        page.Keep(t("cmm_diag_col_avg", "Average (ms)")), page.Keep(t("cmm_diag_col_slowest", "Slowest (ms)"))};
    const auto& headerArray = page.arrays.emplace_back(std::begin(headers), std::end(headers));

    for (const auto& mod : mods) {
        const auto& stats = mod.callbacks;
        const auto health = ClassifyModHealth(stats);
        page.BeginSection("sec_diag_" + mod.mod_id,
            mod.mod_name == mod.mod_id ? mod.mod_id : std::format("{}  [{}]", mod.mod_name, mod.mod_id));

        // 状态徽章复用原生语义色：绿=正常、黄=捕获异常、红=已停用。
        // The status badge reuses the native semantic tones: green = OK, yellow = exceptions caught, red = disabled.
        const char* stateKey = health == ModHealth::Ok ? "cmm_diag_state_ok" :
            health == ModHealth::Exceptions ? "cmm_diag_state_faulted" :
            health == ModHealth::Disabled ? "cmm_diag_state_disabled" : "cmm_diag_state_running";
        auto badge = crimson::Item(CRIMSON_CONTROL_STATUS_BADGE, page.Keep("Diagnostics.State:" + mod.mod_id),
            page.Keep(t("cmm_diag_status", "Status")), crimson::Value(page.Keep(t(stateKey, HealthName(health)))));
        badge.read_only = 1;
        badge.constraints.status_tone = health == ModHealth::Ok ? CRIMSON_STATUS_OK :
            health == ModHealth::Exceptions ? CRIMSON_STATUS_WARNING : CRIMSON_STATUS_ERROR;
        page.Add(badge);

        std::string details = std::format("{}: {}  ·  {}: {}  ·  {}: ABI v{}\n{}: {}\n{}: {}  ·  {}: {}\n{}: {}  ·  {}: {} ms  ·  {}: {} ms{}\n{}: ",
            t("cmm_diag_version", "Version"), mod.mod_version.empty() ? "-" : mod.mod_version,
            t("cmm_diag_author", "Author"), mod.mod_author.empty() ? "-" : mod.mod_author,
            t("cmm_diag_api", "API"), mod.abi_version,
            t("cmm_diag_module", "Module"), mod.module_path.empty() ? "-" : mod.module_path,
            t("cmm_diag_overlays", "Overlay layers"), mod.overlay_layers,
            t("cmm_diag_hotkeys", "Hotkey listeners"), mod.hotkey_listeners,
            t("cmm_diag_calls", "Callback calls"), stats.calls,
            t("cmm_diag_avg", "Average"), AverageMilliseconds(stats.total_us, stats.calls),
            t("cmm_diag_slowest", "Slowest"), Milliseconds(stats.slowest_us),
            stats.slowest_name ? std::format(" ({})", stats.slowest_name) : std::string(),
            t("cmm_diag_last_error", "Last error"));
        if (const auto& error = stats.last_error; error.callback) {
            details += std::format("{}  ·  {}  ·  {}", LocalClock(error.system_time), error.callback,
                error.timeout ? std::format("{} ({} ms)", t("cmm_diag_err_timeout", "Timed out"), error.elapsed_ms) :
                                std::format("{} {}", t("cmm_diag_err_exception", "Exception"), ExceptionText(error.exception_code)));
        } else {
            details += t("cmm_diag_none", "None");
        }
        if (!stats.kind_count) details += "\n" + t("cmm_diag_never_called", "No callbacks have been called yet.");
        page.Add(crimson::LongText(page.Keep("Diagnostics.Info:" + mod.mod_id), "", page.Keep(std::move(details))));

        if (stats.kind_count) {
            std::vector<const char*> cells;
            cells.reserve(static_cast<std::size_t>(stats.kind_count) * 6);
            for (std::uint32_t k = 0; k < stats.kind_count; ++k) {
                const auto& kind = stats.kinds[k];
                cells.push_back(kind.name);
                cells.push_back(page.Keep(std::to_string(kind.calls)));
                cells.push_back(page.Keep(std::to_string(kind.timeouts)));
                cells.push_back(page.Keep(std::to_string(kind.exceptions)));
                cells.push_back(page.Keep(AverageMilliseconds(kind.total_us, kind.calls)));
                cells.push_back(page.Keep(Milliseconds(kind.slowest_us)));
            }
            const auto& cellArray = page.arrays.emplace_back(std::move(cells));
            auto table = crimson::Item(CRIMSON_CONTROL_TABLE, page.Keep("Diagnostics.Calls:" + mod.mod_id), "");
            table.read_only = 1;
            table.constraints.table_headers = headerArray.data();
            table.constraints.table_column_count = static_cast<std::uint32_t>(headerArray.size());
            table.constraints.table_cells = cellArray.data();
            table.constraints.table_row_count = stats.kind_count;
            page.Add(table);
        }

        if (health == ModHealth::Disabled) {
            // 原生确认框说明风险；处理函数仍会再次检查调用是否已返回。
            // The native confirm prompt explains the risk; the handler re-checks that the call has returned.
            auto button = crimson::Button(page.Keep(kDiagnosticsReEnablePrefix + mod.mod_id),
                page.Keep(t("cmm_diag_reenable_title", "Re-enable Callbacks")), page.Keep(t("cmm_diag_reenable_btn", "Re-enable")),
                page.Keep(t("cmm_diag_reenable_desc", "")));
            button.constraints.confirm_title = page.Keep(t("cmm_diag_confirm_title", "Re-enable this mod?"));
            button.constraints.confirm_message = page.Keep(t("cmm_diag_confirm_body", "Re-enable this mod?"));
            button.constraints.confirm_yes_text = page.Keep(t("cmm_diag_reenable_btn", "Re-enable"));
            page.Add(button);
        } else if (health == ModHealth::DisabledRunning) {
            page.Add(crimson::LongText(page.Keep("Diagnostics.Wait:" + mod.mod_id), "", page.Keep(std::format("{}\n{}: {} ms",
                t("cmm_diag_wait", ""), t("cmm_diag_running_for", "Running for"), stats.running_ms))));
        }
    }

    page.sections.reserve(page.ranges.size());
    for (std::size_t i = 0; i < page.ranges.size(); ++i) {
        CrimsonModSection section{};
        section.key = page.sectionKeys[i];
        section.title = page.sectionTitles[i];
        section.items = page.items.data() + page.ranges[i].first;
        section.item_count = static_cast<std::uint32_t>(page.ranges[i].second);
        page.sections.push_back(section);
    }
    out->sections = page.sections.data();
    out->section_count = static_cast<std::uint32_t>(page.sections.size());
    g_seenGeneration.store(GetCallbackDiagnosticsGeneration(), std::memory_order_relaxed);
    return true;
}

CallbackReEnableResult ReEnableModFromDiagnostics(const std::string& mod_id) {
    const auto result = ReEnableModCallbacks(mod_id);
    if (result == CallbackReEnableResult::Enabled) {
        // 停用期间加载失败的名称与页签需要重新向模组查询。
        // Names and tabs that failed to load while disabled must be queried from the mod again.
        auto& registry = ModRegistry::Instance();
        registry.RefreshModList();
        registry.RefreshTab(mod_id, "");
    }
    return result;
}

bool HandleDiagnosticsButton(const char* item_key) {
    if (!item_key) return false;
    const std::string key(item_key);
    auto& registry = ModRegistry::Instance();
    if (key == kDiagnosticsCopyKey) {
        const auto report = FormatDiagnosticsReport(registry.GetDiagnosticsSnapshot(), GetCallbackTimeoutMs());
        const bool copied = OverlayInput::WriteClipboardUtf8(OverlayInput::Instance().GetAttachedWindow(), report);
        g_copyState.store(copied ? 1 : 2, std::memory_order_relaxed);
    } else if (key.starts_with(kDiagnosticsReEnablePrefix)) {
        ReEnableModFromDiagnostics(key.substr(std::char_traits<char>::length(kDiagnosticsReEnablePrefix)));
    } else if (key != kDiagnosticsRefreshKey) {
        return false;
    }
    registry.RefreshTab(kDiagnosticsHostModId, kDiagnosticsTabKey);
    return true;
}

bool RefreshDiagnosticsIfChanged() {
    const auto generation = GetCallbackDiagnosticsGeneration();
    if (g_seenGeneration.exchange(generation, std::memory_order_relaxed) == generation) return false;
    return ModRegistry::Instance().RefreshTab(kDiagnosticsHostModId, kDiagnosticsTabKey);
}

}
