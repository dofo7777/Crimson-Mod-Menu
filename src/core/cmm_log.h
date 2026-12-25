#pragma once

// 日志与崩溃诊断模块头文件
// Header for the logging and crash-diagnostics module

#include <windows.h>

#include <cstdint>
#include <string>

namespace cmm {

// 启动异步诊断写入器（带时间戳的会话日志 + 旧日志保留清理）
// Start the async diagnostics writer (timestamped session log + retention pruning).
void InitLog(void* module_handle);
// 关闭日志系统并释放资源
// Shut down the logging system and release resources
void ShutdownLog();
// 同步刷盘当前已入队的宿主日志，供导出支持日志前调用
// Synchronously flush currently queued host logs, e.g. before exporting support logs
void FlushLog();
// 捕获进程模块库存并写入会话日志，随后记录运行中加载的模块
// Capture the process module inventory into the session log, then record modules loaded at runtime
void CaptureModuleInventory();
// 加载器通知入口：只复制有界路径并排队，不在回调内写日志
// Loader notification entry: copy the bounded path and queue it without logging inside the callback
void OnModuleLoadNotification(std::uint32_t reason, const void* notification_data) noexcept;
// 补发模块记录写线程的唤醒信号
// Resend the wake signal of the module record writer
void ModuleInventoryTick();
// 唤醒模块记录写线程并等待队列排空（最多 500ms），供日志导出在最终刷盘前调用
// Wake the module record writer and wait for the queue to drain (up to 500 ms); called before the final flush in a log export
void FlushModuleInventory();
// 注销加载通知并等待模块记录写线程退出；超时返回 false 并保留全部状态，允许稍后重试。
// Unregister load notifications and wait for the module record writer to exit; returns false on timeout and keeps all state so a later call can retry.
bool ShutdownModuleInventory();
// 写入一条示例日志（用于验证日志管线是否正常）
// Write a sample log entry (to verify the log pipeline works)
void SampleLog();
// 记录当前游戏窗口信息
// Log information about the current game window
void LogGameWindow(HWND window, const char* reason);
// 获取当前会话日志文件的完整路径
// Get the full path of the current session log file
std::wstring GetLogFilePath();
// 运行时启用或关闭诊断日志输出（关闭时清空待写队列并停止写入文件）
// Enable or disable diagnostic logging at runtime (disabling clears pending lines and stops file writes)
void SetLoggingEnabled(bool enabled);
bool IsHostLoggingEnabled() noexcept;

// 安装未处理异常崩溃处理器（生成崩溃转储/日志）
// Install the unhandled-exception crash handler (dump/log on crash)
void InstallCrashHandler(HWND (*gameWindow)() = nullptr);
// 卸载崩溃处理器
// Uninstall the crash handler
bool UninstallCrashHandler();

// 可变参数日志接口：普通信息
// printf-style log helper: info level
void LogInfo(const char* fmt, ...);
// 警告级别
// warning level
void LogWarn(const char* fmt, ...);
// 错误级别
// error level
void LogError(const char* fmt, ...);

} // namespace cmm
