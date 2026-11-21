#pragma once

#include <windows.h>

#include <string>

namespace cmm {

// 宿主自身配置（通过后台线程异步读写 CrimsonModMenu.ini，绝不在游戏线程执行磁盘 I/O）
struct HostConfig {
    std::string language_override = "Auto";
};

class HostConfigStore {
public:
    static HostConfigStore& Instance();

    // 设置配置文件路径（默认位于游戏可执行文件同级目录 CrimsonModMenu.ini）
    void SetPath(std::wstring path);
    void InitDefaultPath();
    std::wstring GetPath() const;

    // 同步读取配置（仅在启动线程或单元测试调用）
    HostConfig Load();

    // 更新内存配置并标记为待写入（游戏线程安全，无阻塞 I/O）
    void UpdateLanguageOverride(const std::string& lang_code);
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
