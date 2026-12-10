#pragma once

#include <windows.h>

#include <string_view>

namespace cmm::thread_dump {

using WindowProvider = HWND (*)();
inline constexpr int kMaxReportsPerType = 5;

// 判断模块名是否属于线程启动链路的系统模块，例如 ntdll、kernel32 与 CRT 运行时。
// Reports whether a module name belongs to the system thread start chain, such as ntdll, kernel32 and the CRT runtime.
bool IsThreadStartModule(std::wstring_view name);

void SetRetentionLimit(int limit);
bool Start(const wchar_t* logBase, WindowProvider window = nullptr);
bool Stop();
void OnException(EXCEPTION_POINTERS* exception, bool unhandled);
void OnCallbackTimeout(DWORD threadId);

}
