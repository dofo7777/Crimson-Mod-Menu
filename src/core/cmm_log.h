#pragma once

#include <cstdint>

namespace cmm {

// Start the host diagnostics writer.
void InitLog(void* module_handle);
void ShutdownLog();
void SampleLog();

// Read one stack slot and accept only addresses in executable image pages.
std::uintptr_t ExecutableReturnCandidate(std::uintptr_t stack_pointer) noexcept;

void InstallCrashHandler();
void UninstallCrashHandler();

void LogInfo(const char* fmt, ...);
void LogWarn(const char* fmt, ...);
void LogError(const char* fmt, ...);

} // namespace cmm
