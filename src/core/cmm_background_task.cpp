#include "cmm_background_task.h"
#include "cmm_log.h"
#include <windows.h>
#include <objbase.h>
#include <array>
#include <new>

namespace cmm {
namespace {
std::array<std::atomic<bool>, static_cast<size_t>(BackgroundLane::Count)> g_busy{};

struct WorkItem {
    BackgroundLane lane;
    BackgroundApartment apartment;
    std::function<void(bool)> work;
    HMODULE module = nullptr;
};

DWORD WINAPI BackgroundThread(void* context) {
    HMODULE module = nullptr;
    BackgroundLane lane{};
    {
        std::unique_ptr<WorkItem> item(static_cast<WorkItem*>(context));
        module = item->module;
        lane = item->lane;
        const DWORD flags = item->apartment == BackgroundApartment::Sta
            ? COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE : COINIT_MULTITHREADED;
        const HRESULT hr = CoInitializeEx(nullptr, flags);
        if (FAILED(hr)) LogWarn("Background task COM initialization failed (lane=%u, HRESULT=0x%08lX)",
            static_cast<unsigned>(lane), static_cast<unsigned long>(hr));
        try { item->work(SUCCEEDED(hr)); }
        catch (...) { LogWarn("Background task failed (lane=%u)", static_cast<unsigned>(lane)); }
        // 先释放所有任务捕获和局部 COM 对象，再退出单元和释放模块引用。
        // Release task captures and local COM objects before leaving the apartment and releasing the module reference.
        item.reset();
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    g_busy[static_cast<size_t>(lane)].store(false, std::memory_order_release);
    FreeLibraryAndExitThread(module, 0);
}
}

bool IsBackgroundLaneBusy(BackgroundLane lane) {
    return g_busy[static_cast<size_t>(lane)].load(std::memory_order_acquire);
}

bool RunBackgroundTask(BackgroundLane lane, BackgroundApartment apartment, std::function<void(bool)> work) {
    auto& busy = g_busy[static_cast<size_t>(lane)];
    if (busy.exchange(true, std::memory_order_acq_rel)) return false;
    auto item = std::unique_ptr<WorkItem>(new (std::nothrow) WorkItem{lane, apartment, std::move(work)});
    if (!item) { busy.store(false, std::memory_order_release); return false; }
    // 持有模块引用直到线程退出，关闭菜单及宿主关闭流程均不等待不可取消的系统调用。
    // Retain the module until thread exit; menu and host shutdown never wait for uncancellable system calls.
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&BackgroundThread), &item->module)) {
        const auto error = GetLastError();
        busy.store(false, std::memory_order_release);
        LogWarn("Could not retain background task module (Windows error %lu)", error);
        return false;
    }
    auto* context = item.release();
    HANDLE thread = CreateThread(nullptr, 0, BackgroundThread, context, 0, nullptr);
    if (!thread) {
        const auto error = GetLastError();
        item.reset(context);
        FreeLibrary(item->module);
        busy.store(false, std::memory_order_release);
        LogWarn("Could not create background task thread (Windows error %lu)", error);
        return false;
    }
    CloseHandle(thread);
    return true;
}

}
