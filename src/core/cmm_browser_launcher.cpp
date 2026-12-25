#include "cmm_browser_launcher.h"
#include "cmm_background_task.h"
#include "cmm_log.h"
#include <windows.h>
#include <shellapi.h>

namespace cmm {
namespace {
using ShellExecuteFn = BOOL (WINAPI*)(SHELLEXECUTEINFOW*);
#ifdef CMM_UNIT_TESTS
std::atomic<ShellExecuteFn> g_shellExecute{&ShellExecuteExW};
#endif
}

bool OpenBrowserAsync(std::wstring url) {
    if (url.empty()) return false;
    // 集中强制 http/https scheme 白名单与非空 host，不再完全依赖调用方预验证（当前调用链已有校验，此处为纵深防御兜底）。
    // Centrally enforce an http/https scheme allowlist with a non-empty host instead of relying solely on caller pre-validation (current call chains already validate; this is defense in depth).
    const std::size_t schemeEnd = url.find(L"://");
    if (schemeEnd == std::wstring::npos) return false;
    std::wstring scheme = url.substr(0, schemeEnd);
    if (!scheme.empty()) CharLowerBuffW(scheme.data(), static_cast<DWORD>(scheme.size()));
    if (scheme != L"http" && scheme != L"https") return false;
    const std::size_t hostBegin = schemeEnd + 3;
    if (hostBegin >= url.size()) return false;
    const std::size_t hostEnd = url.find_first_of(L"/?#", hostBegin);
    if (hostEnd == hostBegin) return false;
    ShellExecuteFn execute = &ShellExecuteExW;
#ifdef CMM_UNIT_TESTS
    execute = g_shellExecute.load(std::memory_order_acquire);
#endif
    return RunBackgroundTask(BackgroundLane::Browser, BackgroundApartment::Sta,
        [url = std::move(url), execute](bool initialized) {
            if (!initialized) return;
            // Shell 的异步标志不保证立即返回；在独立 STA 中完成启动握手后才释放网址。
            // Shell's async flag does not guarantee an immediate return; finish launch negotiation on a separate STA before releasing the URL.
            SHELLEXECUTEINFOW request{};
            request.cbSize = sizeof(request);
            request.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            // 不设置游戏窗口所有者，任务只持有网址副本。
            // Leave the game window owner unset; the task only holds a URL copy.
            request.lpVerb = L"open";
            request.lpFile = url.c_str();
            request.nShow = SW_SHOWNORMAL;
            LogInfo("Mod homepage browser launch started on worker thread");
            if (!execute(&request)) LogWarn("Could not open mod homepage (Windows error %lu)", GetLastError());
            else LogInfo("Mod homepage browser launch completed");
        });
}

#ifdef CMM_UNIT_TESTS
void SetBrowserShellExecuteForTests(ShellExecuteFn execute) {
    g_shellExecute.store(execute ? execute : &ShellExecuteExW, std::memory_order_release);
}

bool IsBrowserLaunchPendingForTests() { return IsBackgroundLaneBusy(BackgroundLane::Browser); }
#endif

}
