#pragma once

// 文件用途：宿主自身配置（CrimsonModMenu.ini）的声明与异步存取接口
// File purpose: declarations and async access interface for the host's own config (CrimsonModMenu.ini)

#include <windows.h>

#include <string>

namespace cmm {

// 宿主自身配置（通过后台线程异步读写 CrimsonModMenu.ini，绝不在游戏线程执行磁盘 I/O）
// Host's own config (read/written asynchronously via a background thread; never do disk I/O on the game thread)
struct HostConfig {
    std::string language_override = "Auto";      // 语言覆盖（"Auto" 表示跟随游戏/系统语言）
                                                 // Language override ("Auto" follows the game/system language)
    std::string toggle_key        = "F5"; // 默认 F5（虚拟键码 116 = VK_F5）
                                                 // Default F5 (virtual-key code 116 = VK_F5)
    std::string gamepad_toggle    = "Back,LeftShoulder";   // 默认 LB + View（XInput 手柄组合键）
                                                 // Default LB + View (XInput button combo)
    bool        auto_save         = false;       // 默认关闭“自动保存”：修改与保存分离，退出前弹窗询问是否保存
                                                 // Auto-save off by default: edits and saves are separated, prompt before exit
    bool        force_gamepad_ui  = false;       // 强制使用手柄风格 UI（键鼠用户也可预览手柄图标与虚拟键盘）
                                                 // Force gamepad-style UI (lets keyboard/mouse users preview gamepad icons and virtual keyboard)
    // 鼠标模式也在编辑时显示虚拟键盘。
    // Show the virtual keyboard while editing in mouse mode as well.
    bool        force_virtual_keyboard = false;
    bool        virtual_gamepad_overlay = false; // 显示可点击的虚拟手柄测试面板，用鼠标模拟手柄按键驱动 UI
                                                 // Show clickable virtual gamepad test overlay to drive the UI with simulated gamepad buttons
};

// 配置仓库单例：内存快照 + 后台线程异步落盘
// Config store singleton: in-memory snapshot plus background-thread async persistence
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
    void UpdateAutoSave(bool enabled);
    void UpdateForceGamepadUi(bool enabled);
    void UpdateForceVirtualKeyboard(bool enabled);
    void UpdateVirtualGamepadOverlay(bool enabled);
    // 恢复为内置默认值
    // Restore built-in default values
    void ResetDefaults();
    // 获取当前内存配置快照
    // Get a snapshot of the current in-memory config
    HostConfig GetSnapshot() const;

    // 请求后台线程立即落盘（非阻塞）
    // Request the background thread to persist immediately (non-blocking)
    void RequestAsyncSave();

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

} // namespace cmm
