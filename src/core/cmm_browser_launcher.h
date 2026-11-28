#pragma once

#include <string>

#ifdef CMM_UNIT_TESTS
#include <windows.h>
#include <shellapi.h>
#endif

namespace cmm {

// 提交已验证的网页地址；系统启动在独立线程执行，忙碌时忽略重复请求。
// Submit a validated web URL; shell launch runs on a separate thread and duplicate requests are ignored while busy.
bool OpenBrowserAsync(std::wstring url);

#ifdef CMM_UNIT_TESTS
// 仅替换工作线程中的系统调用，让测试覆盖真实异步调度而不启动浏览器。
// Replace only the worker's shell call so tests exercise real asynchronous dispatch without opening a browser.
void SetBrowserShellExecuteForTests(BOOL (WINAPI* execute)(SHELLEXECUTEINFOW*));
bool IsBrowserLaunchPendingForTests();
#endif

}
