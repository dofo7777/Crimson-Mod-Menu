#pragma once

#include "cmm_thread_dump.h"

// 文件用途：宿主自身配置（CrimsonModMenu.ini）的声明与异步存取接口
// File purpose: declarations and async access interface for the host's own config (CrimsonModMenu.ini)

#include <windows.h>
#include "cmm_callback_watchdog.h"

#include <map>
#include <string>
#include <vector>

namespace cmm {

// 手柄图标外观独立于输入设备与按键绑定，默认沿用 Xbox。
// Gamepad icon appearance is independent of the input device and bindings, defaulting to Xbox.
enum class GamepadIconStyle { Xbox, PlayStation, Auto };
enum class MenuBackgroundMode { Automatic, Menu, Gameplay };
enum class OverlayRendererMode { Present, DirectComposition };

// 稳定收藏身份；整个模组和单个控件分别作为独立快捷入口。
// Stable favorite identity; whole mods and individual controls form separate shortcuts.
struct RadialEntry {
    std::string mod_id, tab_key, item_key;
    bool operator==(const RadialEntry&) const = default;
};

// 宿主自身配置（通过后台线程异步读写 CrimsonModMenu.ini，绝不在游戏线程执行磁盘 I/O）
// Host's own config (read/written asynchronously via a background thread; never do disk I/O on the game thread)
struct HostConfig {
    // 后端只在启动时读取；后备模式使用独立硬件表面，不安装游戏图形钩子。
    // Read the backend only at startup; fallback uses an independent hardware surface without installing game graphics hooks.
    OverlayRendererMode renderer = OverlayRendererMode::Present;
    bool isolate_direct_composition = false;
    // 不透明度是原生背景强度的百分比；自动模式只切换背景，不覆盖玩家保存的值。
    // Opacity is a percentage of the native backdrop strength; automatic mode switches backgrounds without overwriting saved values.
    MenuBackgroundMode menu_background = MenuBackgroundMode::Automatic;
    unsigned menu_background_opacity = 100;
    unsigned radial_background_opacity = 100;
    // 跟随游戏字体大小设置（读取 user_engine_option_save.xml 的 _uiMinFontSize）。
    // Follow the game's font size setting (reads _uiMinFontSize from user_engine_option_save.xml).
    bool        follow_game_font_size = true;
    // 手动字体缩放百分比（50-200），仅在 follow_game_font_size=false 时生效；100 为原始大小。
    // Manual font scale percent (50-200), only used when follow_game_font_size is false; 100 is the original size.
    unsigned    ui_font_scale_percent = 100;
    // 从游戏 XML 检测到的 _uiMinFontSize 值（只读，仅用于显示）；默认 15。
    // The _uiMinFontSize value detected from the game XML (read-only, for display only); defaults to 15.
    int         game_ui_min_font_size = 15;
    // 自动透明度（仅非 DComp 的 PRESENT 后端生效，默认关闭）。
    // Auto opacity (only effective on the non-DComp PRESENT backend, off by default).
    bool        auto_opacity_enabled = false;
    // 画面较暗时使用的菜单背景不透明度（0-100%）。
    // Menu backdrop opacity used when the game frame is dark (0-100%).
    unsigned    auto_opacity_dark = 85;
    // 画面较亮时使用的菜单背景不透明度（0-100%）。
    // Menu backdrop opacity used when the game frame is bright (0-100%).
    unsigned    auto_opacity_bright = 45;
    // 亮度阈值（0-255，默认 128）；配合迟滞区间防止阈值附近抖动。
    // Brightness threshold (0-255, default 128); a hysteresis band prevents oscillation near the threshold.
    unsigned    auto_opacity_threshold = 128;
    // 内嵌音效使用独立音量，百分比 0 至 100；0 为静音。
    // Embedded audio has independent volume, from 0 through 100 percent; zero mutes it.
    unsigned ui_sound_volume = 100;
    // 超时单位为毫秒；0 关闭监测，100 至 60000 有效，默认 2000。
    // Timeout is in milliseconds; 0 disables monitoring, 100 through 60000 are valid, default 2000.
    std::uint32_t callback_timeout_ms = kDefaultCallbackTimeoutMs;
    std::string language_override = "Auto";      // 语言覆盖（"Auto" 表示跟随游戏/系统语言）
                                                 // Language override ("Auto" follows the game/system language)
    // 默认 F5，以可读按键名称存储。
    // Default F5, stored as a readable key name.
    std::string toggle_key = "F5";
    // 默认 LB + View，使用 CrimsonRoute 的逗号分隔名称。
    // Default LB + View, using CrimsonRoute's comma-separated names.
    std::string gamepad_toggle = "Back,LeftShoulder";
    // 轮盘快捷菜单：按住键盘键或手柄组合打开，默认 F6 与 RB + View，不与菜单开关键冲突。
    // Radial quick menu: opened by holding a key or pad combo, default F6 and RB + View, distinct from the menu toggle.
    bool        radial_enabled = true;
    std::string radial_key = "F6";
    std::string radial_gamepad = "Back,RightShoulder";
    // 根轮盘收藏按玩家添加顺序保存；空页签和控件键表示整个模组。
    // Root-wheel favorites preserve insertion order; empty tab and item keys represent the entire mod.
    std::vector<RadialEntry> radial_entries;
    GamepadIconStyle gamepad_icon_style = GamepadIconStyle::Xbox;
    // 允许模组提交 Toast；关闭时清理活动与等待通知。
    // Allow mod Toast submissions; disabling clears active and waiting notifications.
    bool        toasts_enabled = true;
    bool        auto_save         = false;       // 默认关闭“自动保存”：修改与保存分离，退出前弹窗询问是否保存
                                                 // Auto-save off by default: edits and saves are separated, prompt before exit
    // 性能诊断默认开启：关闭后该页签整体隐藏且渲染循环不再取时钟。
    // Performance diagnostics are enabled by default; when disabled, the tab is hidden and the render loop stops reading the clock.
    bool        diagnostics_enabled = true;
    // 诊断聚合写盘周期，默认 60 秒，允许 10 到 600 秒。
    // Aggregation period for diagnostics output, 60 seconds by default, valid from 10 through 600 seconds
    int         crash_reports_per_type = thread_dump::kMaxReportsPerType;
    unsigned    diagnostics_period_seconds = 60;
    // 紧凑性能叠加层默认关闭；开关只控制绘制与采样，不影响其它诊断数据。
    // The compact performance overlay starts off; its switch only gates drawing and sampling, never the other diagnostics.
    bool        compact_overlay = false;
    // 背景不透明度百分比，20 到 100，默认 62。
    // Background opacity percent, 20 through 100, defaulting to 62.
    unsigned    compact_overlay_opacity = 62;
    // 背景颜色，只用 RGB；透明度由上一项控制。
    // Background colour in plain RGB; the opacity above carries the alpha.
    unsigned    compact_overlay_rgb = 0x000000u;
    // 显示角落：0 左上、1 右上、2 左下、3 右下，与屏幕边缘固定留 5 像素。
    // Display corner: 0 top left, 1 top right, 2 bottom left, 3 bottom right, keeping a fixed 5-pixel screen edge.
    unsigned    compact_overlay_corner = 0;
    bool        logging_enabled   = true;        // 是否启用诊断日志文件输出（可在菜单或 INI 中关闭）
                                                 // Whether diagnostic log file output is enabled (can be disabled in menu or INI)
    bool        force_gamepad_ui  = false;       // 强制使用手柄风格 UI（键鼠用户也可预览手柄图标与虚拟键盘）
                                                 // Force gamepad-style UI (lets keyboard/mouse users preview gamepad icons and virtual keyboard)
    // 鼠标模式也在编辑时显示虚拟键盘。
    // Show the virtual keyboard while editing in mouse mode as well.
    bool        force_virtual_keyboard = false;
    bool        virtual_gamepad_overlay = false; // 显示可点击的虚拟手柄测试面板，用鼠标模拟手柄按键驱动 UI
                                                 // Show clickable virtual gamepad test overlay to drive the UI with simulated gamepad buttons
    // 玩家在模组列表中的启停选择（[Mods] 小节，mod_id=0/1）；未列出的模组视为启用。
    // The player's per-mod enable choice from the mod list ([Mods] section, mod_id=0/1); unlisted mods count as enabled.
    std::map<std::string, bool> mod_enabled;
};

// 配置仓库单例：内存快照 + 后台线程异步落盘
// Config store singleton: in-memory snapshot plus background-thread async persistence
enum class MenuSaveResult { None, Saved, Failed };

// 紧凑性能叠加层的绘制参数：渲染线程每帧读取，全部是标量，不加锁也不复制容器。
// Draw parameters for the compact performance overlay: read every frame by the render thread as plain scalars, with no
// locking and no container copies.
struct CompactOverlaySettings {
    bool     enabled = false;
    unsigned opacity_percent = 62;
    unsigned rgb = 0x000000u;
    unsigned corner = 0;
};

class HostConfigStore {
public:
    static HostConfigStore& Instance();

    // 设置配置文件路径（默认位于模块同级目录 CrimsonModMenu.ini）
    // Set the config file path (defaults to CrimsonModMenu.ini next to the module)
    void SetPath(std::wstring path);
    // 根据宿主模块句柄推导默认配置路径
    // Derive the default config path from the host module handle
    void InitDefaultPath(HMODULE self_module = nullptr);
    // 获取当前配置文件路径
    // Get the current config file path
    std::wstring GetPath() const;

    // 绑定后台保存唤醒事件（调用 RequestAsyncSave 时立即唤醒工作线程落盘）
    // Bind the background save wake event (wakes the worker thread immediately when RequestAsyncSave is called)
    void SetSaveWakeEvent(HANDLE wake_event);

    // 同步读取配置（仅在启动线程或单元测试调用；文件不存在时自动创建默认配置）
    // Synchronously load config (only on the startup thread or in unit tests; creates a default file when missing)
    HostConfig Load();

    // 更新内存配置（游戏线程安全，无阻塞 I/O）
    // Update in-memory config (game-thread safe, no blocking I/O)
    void UpdateLanguageOverride(const std::string& lang_code);
    void UpdateToggleKey(const std::string& binding_str);
    void UpdateGamepadToggle(const std::string& binding_str);
    // 轮盘快捷菜单的开关与按键（非法绑定回退为默认值，空串表示解绑）。
    // Radial quick menu switch and bindings (invalid bindings fall back to defaults, empty unbinds).
    void UpdateRadialEnabled(bool enabled);
    void UpdateRadialKey(const std::string& binding_str);
    void UpdateRadialGamepad(const std::string& binding_str);
    // 收藏变更只更新内存并请求异步写盘；重复添加成功但不改变顺序。
    // Favorite changes update memory and request an async save; duplicate additions succeed without reordering.
    bool HasRadialEntry(const RadialEntry& entry) const;
    bool AddRadialEntry(const RadialEntry& entry);
    bool RemoveRadialEntry(const RadialEntry& entry);
    bool MoveRadialEntry(const RadialEntry& entry, int delta);
    std::uint64_t RadialEntriesRevision() const noexcept;
    void UpdateGamepadIconStyle(GamepadIconStyle style);
    // 图标绘制使用原子快照，避免逐图标锁定配置或访问磁盘。
    // Icon rendering uses an atomic snapshot without per-icon configuration locks or disk access.
    GamepadIconStyle GetGamepadIconStyle() const noexcept;
    void SetNativePlayStationInput(bool native) noexcept;
    void UpdateToastsEnabled(bool enabled);
    // 性能诊断开关与聚合周期；关闭时立刻停止采样
    // Performance diagnostics switch and aggregation period; disabling stops sampling immediately
    void UpdateDiagnosticsEnabled(bool enabled);
    void UpdateCrashReportsPerType(int limit);
    void UpdateDiagnosticsPeriodSeconds(unsigned seconds);
    // 紧凑性能叠加层的开关与外观：只写原子快照，菜单条目改动后下一帧立即生效。
    // Compact overlay switch and appearance: they only rewrite an atomic snapshot, so a menu edit takes effect next frame.
    void UpdateCompactOverlayEnabled(bool enabled);
    void UpdateCompactOverlayOpacity(unsigned percent);
    void UpdateCompactOverlayColor(unsigned rgb);
    // 显示角落只接受 0 到 3，其余取值忽略。
    // The display corner only accepts 0 through 3, anything else is ignored.
    void UpdateCompactOverlayCorner(unsigned corner);
    // 读取紧凑性能叠加层参数，供渲染线程决定是否绘制与如何绘制。
    // Read the compact overlay parameters so the render thread can decide whether and how to draw it.
    CompactOverlaySettings GetCompactOverlaySettings() const noexcept;
    bool ToastsEnabled() const noexcept;
    void UpdateAutoSave(bool enabled);
    void UpdateLoggingEnabled(bool enabled);
    void UpdateUiSoundVolume(unsigned percent);
    void UpdateRenderer(OverlayRendererMode renderer);
    void UpdateMenuBackground(MenuBackgroundMode mode);
    void UpdateMenuBackgroundOpacity(unsigned percent);
    void UpdateRadialBackgroundOpacity(unsigned percent);
    // 字体缩放设置：跟随游戏或手动百分比。
    // Font scale settings: follow the game or a manual percent.
    void UpdateFollowGameFontSize(bool follow);
    void UpdateUiFontScalePercent(unsigned percent);
    // 更新从游戏 XML 检测到的字体大小（由后台线程调用，仅更新内存快照）。
    // Update the detected game font size (called by the background thread; updates the in-memory snapshot only).
    void UpdateGameUiMinFontSize(int value);
    // 自动透明度设置。
    // Auto opacity settings.
    void UpdateAutoOpacityEnabled(bool enabled);
    void UpdateAutoOpacityDark(unsigned percent);
    void UpdateAutoOpacityBright(unsigned percent);
    void UpdateAutoOpacityThreshold(unsigned threshold);
    void UpdateForceGamepadUi(bool enabled);
    void UpdateForceVirtualKeyboard(bool enabled);
    void UpdateVirtualGamepadOverlay(bool enabled);
    // 保存的模组启停选择；未记录的模组默认启用。
    // Stored per-mod enable choice; mods without an entry default to enabled.
    bool IsModEnabled(const std::string& mod_id) const;
    void UpdateModEnabled(const std::string& mod_id, bool enabled);
    // 恢复内置默认值，保留模组启停选择和轮盘收藏。
    // Restore built-in defaults while retaining mod enable choices and radial favorites.
    void ResetDefaults();
    // 获取当前内存配置快照
    // Get a snapshot of the current in-memory config
    HostConfig GetSnapshot() const;

    // 请求后台线程立即落盘（非阻塞）
    // Request the background thread to persist immediately (non-blocking)
    void RequestAsyncSave();

    // 菜单编辑即时预览，提交由工作线程写入明确保存的快照。
    // Menu edits are live previews until the worker commits their explicit snapshot.
    void BeginMenuEdit();
    void RequestMenuSave();
    bool DiscardMenuEdits();
    bool MenuSaveFailed() const noexcept;
    MenuSaveResult TakeMenuSaveResult() noexcept;

    // 由后台工作线程定期/唤醒后执行实际原子写盘
    // Perform the actual atomic write, called by the background worker periodically or after wake-up
    bool FlushPendingSave();

    // 同步写盘（仅在退出收尾或单元测试调用）
    // Synchronous write (only during shutdown teardown or in unit tests)
    bool SaveNow();

private:
    HostConfigStore() = default;
    // 将配置原子写入指定文件（先写临时文件再重命名）
    // Atomically write config to the given file (temp file + rename)
    bool WriteConfigFile(const std::wstring& path, const HostConfig& cfg);
};

// 获取当前生效的 UI 内容缩放系数（1.0 = 原始大小）。
// 跟随游戏时 = game_ui_min_font_size / 15.0；手动时 = ui_font_scale_percent / 100.0。
// Get the effective UI content scale factor (1.0 = original size).
// When following the game: game_ui_min_font_size / 15.0; manual: ui_font_scale_percent / 100.0.
float GetUiContentScale() noexcept;

} // namespace cmm
