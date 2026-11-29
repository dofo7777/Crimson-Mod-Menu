// 通知队列实现；只持有自身互斥锁，从不在持锁时调用注册表或模组代码。
// Toast queue implementation; holds only its own mutex and never calls the registry or mod code while locked.
#include "cmm_toasts.h"
#include "cmm_registry.h"
#include "core/cmm_config.h"

#include <algorithm>
#include <cstring>
#include <windows.h>

namespace cmm {
namespace {
bool ValidToast(const CrimsonToast& toast) noexcept {
    return toast.struct_size >= sizeof(CrimsonToast) && toast.text_utf8 && *toast.text_utf8;
}

void ApplyContent(ToastEntry& entry, const CrimsonToast& toast) {
    entry.severity = toast.severity <= CRIMSON_TOAST_ERROR ? toast.severity : CRIMSON_TOAST_INFO;
    entry.title = ToastQueue::CopyUtf8(toast.title_utf8, ToastQueue::kMaxTitleBytes);
    entry.text = ToastQueue::CopyUtf8(toast.text_utf8, ToastQueue::kMaxTextBytes);
    entry.duration_ms = ToastQueue::ClampDuration(toast.duration_ms);
    ++entry.revision;
}
}

ToastQueue& ToastQueue::Instance() {
    static ToastQueue s_instance;
    return s_instance;
}

std::string ToastQueue::CopyUtf8(const char* text, std::size_t maxBytes) {
    if (!text) return {};
    std::size_t length = 0;
    while (length < maxBytes && text[length]) ++length;
    // 截断点若落在多字节字符中间则回退到该字符起点。
    // When the cut lands inside a multi-byte character, back off to that character's start.
    if (length == maxBytes && text[length]) {
        while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u) --length;
    }
    return std::string(text, length);
}

std::uint32_t ToastQueue::ClampDuration(std::uint32_t ms) noexcept {
    if (ms == 0) return CRIMSON_TOAST_DEFAULT_DURATION_MS;
    return std::clamp(ms, CRIMSON_TOAST_MIN_DURATION_MS, CRIMSON_TOAST_MAX_DURATION_MS);
}

bool ToastQueue::TakeRateTokenLocked(const std::string& mod_id, std::uint64_t now) {
    auto [it, inserted] = m_rates.try_emplace(mod_id);
    auto& bucket = it->second;
    if (inserted) bucket.last = now;
    if (now > bucket.last) {
        bucket.tokens = std::min(kRateBurst, bucket.tokens + static_cast<double>(now - bucket.last) / kRateRefillMs);
        bucket.last = now;
    }
    if (bucket.tokens < 1.0) return false;
    bucket.tokens -= 1.0;
    return true;
}

std::uint64_t ToastQueue::Show(const std::string& mod_id, const std::string& mod_name, const CrimsonToast& toast, std::uint64_t now) {
    if (mod_id.empty() || !ValidToast(toast)) return 0;
    ToastEntry entry;
    entry.mod_id = mod_id;
    entry.mod_name = mod_name.empty() ? mod_id : mod_name;
    ApplyContent(entry, toast);
    if (entry.text.empty()) return 0;
    entry.flags = toast.flags;
    entry.queued = now;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!TakeRateTokenLocked(mod_id, now)) return 0;
    // 超过单模组或总量上限时丢弃最早的等待项；没有等待项可丢则拒绝新通知。
    // Over the per-mod or total limit, drop the oldest waiting toast; reject the new one when nothing waiting can be dropped.
    const auto dropOldestWaiting = [&](bool sameMod) {
        const auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const ToastEntry& e) {
            return !e.shown && (!sameMod || e.mod_id == mod_id);
        });
        if (it == m_entries.end()) return false;
        m_entries.erase(it);
        return true;
    };
    if (static_cast<std::size_t>(std::count_if(m_entries.begin(), m_entries.end(),
            [&](const ToastEntry& e) { return e.mod_id == mod_id; })) >= kMaxPerMod && !dropOldestWaiting(true)) return 0;
    if (m_entries.size() >= kMaxTotal && !dropOldestWaiting(false)) return 0;
    entry.id = m_nextId++;
    m_entries.push_back(std::move(entry));
    UpdateWorkLocked();
    return m_entries.back().id;
}

bool ToastQueue::Update(const std::string& mod_id, std::uint64_t id, const CrimsonToast& toast, std::uint64_t now) {
    if (!id || !ValidToast(toast)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const ToastEntry& e) {
        return e.id == id && e.mod_id == mod_id;
    });
    if (it == m_entries.end() || it->leaving) return false;
    ToastEntry updated = *it;
    ApplyContent(updated, toast);
    if (updated.text.empty()) return false;
    if (updated.shown) updated.expires = now + updated.duration_ms;
    *it = std::move(updated);
    return true;
}

bool ToastQueue::Dismiss(const std::string& mod_id, std::uint64_t id, std::uint64_t now) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const ToastEntry& e) {
        return e.id == id && e.mod_id == mod_id;
    });
    if (!id || it == m_entries.end()) return false;
    if (!it->shown) m_entries.erase(it);
    else if (!it->leaving) it->leaving = std::max<std::uint64_t>(now, 1);
    UpdateWorkLocked();
    return true;
}

void ToastQueue::RemoveMod(const std::string& mod_id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::erase_if(m_entries, [&](const ToastEntry& e) { return e.mod_id == mod_id; });
    UpdateWorkLocked();
}

void ToastQueue::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
    m_rates.clear();
    UpdateWorkLocked();
}

std::size_t ToastQueue::Count() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.size();
}

std::vector<ToastEntry> ToastQueue::Advance(std::uint64_t now) {
    std::vector<ToastEntry> visible;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& e : m_entries) {
        e.sound_now = false;
        if (e.shown && !e.leaving && now >= e.expires) e.leaving = std::max<std::uint64_t>(now, 1);
    }
    std::erase_if(m_entries, [&](const ToastEntry& e) {
        return (e.leaving && now >= e.leaving + kLeaveMs) || (!e.shown && now >= e.queued + kMaxWaitMs);
    });
    std::size_t shownCount = static_cast<std::size_t>(std::count_if(m_entries.begin(), m_entries.end(),
        [](const ToastEntry& e) { return e.shown != 0; }));
    // 等待项按入队顺序补位，因此可见项在队列中的顺序即显示顺序。
    // Waiting toasts are promoted in queue order, so the queue order of visible toasts is their display order.
    for (auto& e : m_entries) {
        if (shownCount >= kMaxVisible) break;
        if (e.shown) continue;
        e.shown = std::max<std::uint64_t>(now, 1);
        e.expires = now + e.duration_ms;
        e.sound_now = (e.flags & CRIMSON_TOAST_FLAG_PLAY_SOUND) != 0;
        ++shownCount;
    }
    for (const auto& e : m_entries) if (e.shown) visible.push_back(e);
    UpdateWorkLocked();
    return visible;
}

std::uint64_t ShowModToast(const char* mod_id, const CrimsonToast* toast) {
    if (!mod_id || !*mod_id || !toast) return 0;
    if (!HostConfigStore::Instance().GetSnapshot().toasts_enabled) return 0;
    std::string name;
    if (!ModRegistry::Instance().GetModDisplayName(mod_id, name)) return 0;
    return ToastQueue::Instance().Show(mod_id, name, *toast, GetTickCount64());
}

bool DismissModToast(const char* mod_id, std::uint64_t id) {
    return mod_id && *mod_id && ToastQueue::Instance().Dismiss(mod_id, id, GetTickCount64());
}

bool UpdateModToast(const char* mod_id, std::uint64_t id, const CrimsonToast* toast) {
    return mod_id && *mod_id && toast && ToastQueue::Instance().Update(mod_id, id, *toast, GetTickCount64());
}

} // namespace cmm
