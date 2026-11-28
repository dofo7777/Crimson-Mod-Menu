#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace cmm {

// 每类最多一个任务，各类使用独立线程，阻塞的系统服务不会阻断其他类别。
// Allow one task per category on independent threads so a blocked system service cannot stall other categories.
enum class BackgroundLane { Browser, FontCatalog, FontPreview, Count };
enum class BackgroundApartment { Mta, Sta };
enum class BackgroundStatus { Pending, Ready, Failed };

bool RunBackgroundTask(BackgroundLane lane, BackgroundApartment apartment, std::function<void(bool)> work);
bool IsBackgroundLaneBusy(BackgroundLane lane);

// 结果只在工作线程完成后发布；销毁句柄不等待线程，也不会回调已销毁的界面。
// Publish results only after worker completion; destroying a handle never waits or calls a destroyed UI.
template<class T> struct BackgroundResult {
    std::atomic<BackgroundStatus> status{BackgroundStatus::Pending};
    std::optional<T> value;

    BackgroundStatus Status() const { return status.load(std::memory_order_acquire); }
    const T* Get() const { return Status() == BackgroundStatus::Ready ? &*value : nullptr; }
};

template<class T> using BackgroundTask = std::shared_ptr<const BackgroundResult<T>>;

// 捕获内容必须拥有自己的数据；界面轮询结果并自行核对请求是否仍然有效。
// Captures must own their data; the UI polls results and checks whether the request is still current.
template<class T, class Work>
BackgroundTask<T> SubmitBackgroundTask(BackgroundLane lane, BackgroundApartment apartment, Work work) {
    auto result = std::make_shared<BackgroundResult<T>>();
    if (!RunBackgroundTask(lane, apartment, [result, work = std::move(work)](bool initialized) mutable {
        if (initialized) {
            try {
                result->value.emplace(work());
                result->status.store(BackgroundStatus::Ready, std::memory_order_release);
                return;
            } catch (...) {
                // 失败作为结果发布，异常不得逃逸到系统线程入口。
                // Publish failure as a result instead of letting an exception escape the system thread entry.
            }
        }
        result->status.store(BackgroundStatus::Failed, std::memory_order_release);
    })) return {};
    return result;
}

}
