#pragma once

#include "core/cmm_image.h"

#include <cstddef>
#include <functional>
#include <string>

namespace cmm {

// 线程安全的键盘/手柄快捷键录制器（仅在游戏 UI 线程开启并回调，支持跨线程安全取消）
class KeybindCapture {
public:
    using CommitFn = std::function<void(Address page, std::size_t row_idx, const std::string& binding_str)>;
    using CancelFn = std::function<void(Address page, std::size_t row_idx, bool refresh)>;

    static KeybindCapture& Instance();

    bool Start(Address page, std::size_t row_idx, CommitFn on_commit, CancelFn on_cancel);
    void Stop(bool refresh);
    void StopIfPage(Address page);
    void Shutdown();

    bool IsCapturing() const noexcept;
    bool IsCapturingPage(Address page) const noexcept;

private:
    KeybindCapture() = default;
};

} // namespace cmm
