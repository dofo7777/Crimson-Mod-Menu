#pragma once

#include <windows.h>

#include <string>

namespace cmm {

// 宿主自身配置（通过后台线程异步读写 CrimsonModMenu.ini，绝不在游戏线程执行磁盘 I/O）
struct HostConfig {
    std::string language_override = "Auto";
    std::string toggle_key        = "Key:0+116"; // 默认 F5
    std::string gamepad_toggle    = "Pad:288";   // 默认 LB + View
    bool        auto_save         = false;     // 默认开启“修改与保存分离”，退出前弹窗询问是否保存
};

class HostConfigStore {
public:
    static HostConfigStore& Instance();

    // 设置配置文件路径（默认位于模块同级目录 CrimsonModMenu.ini）
    void SetPath(std::wstring path);
    void InitDefaultPath(HMODULE self_module = nullptr);
    std::wstring GetPath() const;

    // 绑定后台保存唤醒事件（调用 RequestAsyncSave 时立即唤醒工作线程落盘）
    void SetSaveWakeEvent(HANDLE wake_event);

    // 同步读取配置（仅在启动线程或单元测试调用；文件不存在时自动创建默认配置）
    HostConfig Load();

    // 更新内存配置（游戏线程安全，无阻塞 I/O）
    void UpdateLanguageOverride(const std::string& lang_code);
    void UpdateToggleKey(const std::string& binding_str);
    void UpdateGamepadToggle(const std::string& binding_str);
    void UpdateAutoSave(bool enabled);
    void ResetDefaults();
    HostConfig GetSnapshot() const;

    // 请求后台线程立即落盘（非阻塞）
    void RequestAsyncSave();

    // 由后台工作线程定期/唤醒后执行实际原子写盘
    bool FlushPendingSave();

    // 同步写盘（仅在退出收尾或单元测试调用）
    bool SaveNow();

private:
    HostConfigStore() = default;
    bool WriteConfigFile(const std::wstring& path, const HostConfig& cfg);
};

} // namespace cmm
