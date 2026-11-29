// 宿主内置“诊断”页：汇总每个已注册模组的回调健康状况，并提供重新启用与复制报告操作。
// Host built-in "Diagnostics" page: summarizes each registered mod's callback health and offers re-enable and copy-report actions.
#pragma once
#include "cmm_registry.h"

#include <cstdint>
#include <string>
#include <vector>

namespace cmm {

inline constexpr const char* kDiagnosticsHostModId = "CDModMenu";
inline constexpr const char* kDiagnosticsTabKey = "Diagnostics";
inline constexpr const char* kDiagnosticsCopyKey = "Diagnostics.Copy";
inline constexpr const char* kDiagnosticsRefreshKey = "Diagnostics.Refresh";
inline constexpr const char* kDiagnosticsReEnablePrefix = "Diagnostics.ReEnable:";

enum class ModHealth { Ok, Exceptions, Disabled, DisabledRunning };
ModHealth ClassifyModHealth(const ModCallbackDiagnostics& stats);

// 报告固定使用英文，便于模组作者阅读用户提交的问题反馈。
// The report is always English so mod authors can read bug reports submitted by any user.
std::string FormatDiagnosticsReport(const std::vector<ModDiagnosticsInfo>& mods, std::uint32_t timeoutMs);

// 供宿主模组的 get_tab_content 使用；输出指针在同一线程下次调用前有效。
// For the host mod's get_tab_content; output pointers stay valid until the next call on the same thread.
bool BuildDiagnosticsTab(const char* lang_code, CrimsonModTabContent* out);

// 供宿主模组的 on_button_clicked 使用；返回该键是否属于诊断页。
// For the host mod's on_button_clicked; returns whether the key belongs to the diagnostics page.
bool HandleDiagnosticsButton(const char* item_key);

// 只有超时调用已返回时才恢复，并让该模组的列表信息与页签在下次显示时重新加载。
// Re-enable only after the timed-out call returned, and reload the mod's list info and tabs on next display.
CallbackReEnableResult ReEnableModFromDiagnostics(const std::string& mod_id);

// 监视器记录到新的超时、异常或恢复时使诊断页缓存失效；可由任意线程周期调用。
// Invalidate the diagnostics page cache when the watchdog recorded new timeouts, exceptions or re-enables; callable periodically from any thread.
bool RefreshDiagnosticsIfChanged();

}
