#pragma once

#include <windows.h>
#include <string>

namespace cmm {

// Start the async diagnostics writer (timestamped session log + retention pruning).
void InitLog(void* module_handle);
void ShutdownLog();
void SampleLog();
void LogGameWindow(HWND window, const char* reason);
std::wstring GetLogFilePath();

void InstallCrashHandler();
void UninstallCrashHandler();

void LogInfo(const char* fmt, ...);
void LogWarn(const char* fmt, ...);
void LogError(const char* fmt, ...);

} // namespace cmm
