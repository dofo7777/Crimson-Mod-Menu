#pragma once

// 日志与崩溃诊断模块头文件
// Header for the logging and crash-diagnostics module

#include <windows.h>
#include <string>

namespace cmm {

// 启动异步诊断写入器（带时间戳的会话日志 + 旧日志保留清理）
// Start the async diagnostics writer (timestamped session log + retention pruning).
void InitLog(void* module_handle);
// 关闭日志系统并释放资源
// Shut down the logging system and release resources
void ShutdownLog();
// 写入一条示例日志（用于验证日志管线是否正常）
// Write a sample log entry (to verify the log pipeline works)
void SampleLog();
// 记录当前游戏窗口信息
// Log information about the current game window
void LogGameWindow(HWND window, const char* reason);
// 获取当前会话日志文件的完整路径
// Get the full path of the current session log file
std::wstring GetLogFilePath();

// 安装未处理异常崩溃处理器（生成崩溃转储/日志）
// Install the unhandled-exception crash handler (dump/log on crash)
void InstallCrashHandler();
// 卸载崩溃处理器
// Uninstall the crash handler
void UninstallCrashHandler();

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
