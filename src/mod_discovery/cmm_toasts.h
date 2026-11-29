// 非模态通知队列：宿主持有文本副本，所有时间由调用方传入，便于测试使用假时钟。
// Non-modal toast queue: the host owns text copies and callers pass every timestamp so tests can use a fake clock.
#pragma once

#include "crimson_mod_menu_toast_api.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm {

// 单条通知；shown 为 0 表示仍在等待，leaving 非 0 表示正在淡出。
// One toast; shown 0 means it is still waiting and a non-zero leaving means it is fading out.
struct ToastEntry {
    std::uint64_t id = 0;
    std::string mod_id, mod_name, title, text;
    std::uint32_t severity = CRIMSON_TOAST_INFO;
    std::uint32_t duration_ms = CRIMSON_TOAST_DEFAULT_DURATION_MS;
    std::uint32_t flags = 0;
    std::uint64_t queued = 0, shown = 0, expires = 0, leaving = 0;
    // 内容修订号，更新后渲染端据此重新排版。
    // Content revision; the renderer re-lays out the toast after an update.
    std::uint64_t revision = 0;
    // 仅在首次显示的那一帧为真，用于播放一次提示音。
    // True only on the frame the toast first appears, used to play one cue.
    bool sound_now = false;
};

class ToastQueue {
public:
    static constexpr std::size_t kMaxVisible = 4;
    static constexpr std::size_t kMaxPerMod = 6;
    static constexpr std::size_t kMaxTotal = 24;
    static constexpr std::uint64_t kMaxWaitMs = 30000;
    // [GameSeq] 与 cmm_ui_native_motion.h 的模态淡入淡出同量级的进出时长。
    // [GameSeq] Enter and leave durations on the same scale as the modal fades in cmm_ui_native_motion.h.
    static constexpr std::uint64_t kEnterMs = 250;
    static constexpr std::uint64_t kLeaveMs = 250;
    static constexpr double kRateBurst = 5.0;
    static constexpr double kRateRefillMs = 1000.0;
    static constexpr std::size_t kMaxTitleBytes = 128;
    static constexpr std::size_t kMaxTextBytes = 512;

    static ToastQueue& Instance();
    ToastQueue() = default;
    ToastQueue(const ToastQueue&) = delete;
    ToastQueue& operator=(const ToastQueue&) = delete;

    // 校验并复制输入；mod_name 为显示用名称。返回 0 表示拒绝。
    // Validate and copy the input; mod_name is the display name. Returns 0 on rejection.
    std::uint64_t Show(const std::string& mod_id, const std::string& mod_name, const CrimsonToast& toast, std::uint64_t now);
    bool Update(const std::string& mod_id, std::uint64_t id, const CrimsonToast& toast, std::uint64_t now);
    bool Dismiss(const std::string& mod_id, std::uint64_t id, std::uint64_t now);
    void RemoveMod(const std::string& mod_id);
    void Clear();

    // 推进到 now：过期项开始淡出、移除已结束项、按先进先出补位，返回按显示顺序排列的可见项。
    // Advance to now: start fading expired toasts, drop finished ones, promote waiting ones FIFO, and return visible toasts in display order.
    std::vector<ToastEntry> Advance(std::uint64_t now);
    // 每帧无锁查询；队列为空时 Present 钩子保持空闲提前返回。
    // Lock-free per-frame query; with an empty queue the Present hook keeps its idle early-out.
    bool HasWork() const noexcept { return m_hasWork.load(std::memory_order_acquire); }
    std::size_t Count() const;

    // 输入规范化：截断字节数并退回到 UTF-8 字符边界。
    // Input normalization: cut to the byte limit and back off to a UTF-8 character boundary.
    static std::string CopyUtf8(const char* text, std::size_t maxBytes);
    static std::uint32_t ClampDuration(std::uint32_t ms) noexcept;

private:
    void UpdateWorkLocked() noexcept { m_hasWork.store(!m_entries.empty(), std::memory_order_release); }
    bool TakeRateTokenLocked(const std::string& mod_id, std::uint64_t now);

    struct RateBucket { double tokens = kRateBurst; std::uint64_t last = 0; };
    mutable std::mutex m_mutex;
    std::deque<ToastEntry> m_entries;
    std::unordered_map<std::string, RateBucket> m_rates;
    std::uint64_t m_nextId = 1;
    std::atomic<bool> m_hasWork{false};
};

// 导出层入口：校验宿主开关与模组注册后使用系统时钟入队。
// Export-layer entry points: check the host switch and mod registration, then queue with the system clock.
std::uint64_t ShowModToast(const char* mod_id, const CrimsonToast* toast);
bool DismissModToast(const char* mod_id, std::uint64_t id);
bool UpdateModToast(const char* mod_id, std::uint64_t id, const CrimsonToast* toast);

} // namespace cmm
