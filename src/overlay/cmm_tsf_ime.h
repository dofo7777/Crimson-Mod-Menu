#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <functional>
#include <windows.h>

struct ITfCandidateListUIElement;

namespace cmm::ui { class UiTheme; }

// 本文件：TSF UI-Less 输入法候选词采集器声明 —— 在游戏窗口线程拦截微软拼音、搜狗、微信/QQ 与 Rime 等输入法的候选词列表
// This file: declares the TSF UI-Less IME candidate collector — captures candidate lists from Microsoft Pinyin, Sogou, WeChat/QQ and Rime on the game window thread.

namespace cmm {
// 系统输入配置变化由 TSF 通知窗口线程，再发布给渲染线程。
// TSF notifies the window thread of input profile changes before publishing to the render thread.
inline constexpr UINT kMsgSystemInputMethodChanged = WM_APP + 0x439;
inline constexpr ULONG_PTR kVirtualImeInputTag = 0x434D4D49;
inline bool IsVirtualImeInput(LPARAM extra) { return (static_cast<ULONG_PTR>(extra) & 0xFFFFFFFFu) == kVirtualImeInputTag; }
// 读取窗口消息当前携带的输入法来源和编辑会话。
// Read the IME origin tag and edit session attached to the current window message.
inline std::pair<std::uint32_t, ULONG_PTR> ExtractVirtualImeInput(LPARAM extra) {
    const ULONG_PTR value = static_cast<ULONG_PTR>(extra);
    return {static_cast<std::uint32_t>(value >> 32), value & 0xFFFFFFFFu};
}
// 过期输入法消息只允许继续被叠加层吞掉，不能进入游戏热键或输入队列。
// A stale IME message may only be swallowed by the overlay and must not enter game hotkeys or the input queue.
inline bool ShouldSwallowVirtualImeInput(LPARAM extra, bool editing, std::uint32_t activeSession) {
    const auto [session, tag] = ExtractVirtualImeInput(extra);
    return tag == kVirtualImeInputTag && (!editing || session != activeSession);
}
// 同一编辑会话中，Ctrl 伪键松键后的匹配字母被其来源标记精确拦截。
// In one edit session, the origin tag precisely blocks the matching letter after its Ctrl pseudo key releases.
inline bool ShouldGuardVirtualImeCharacter(LPARAM extra, bool editing, std::uint32_t activeSession,
                                           wchar_t character, unsigned releasedLetters) noexcept {
    const auto [session, tag] = ExtractVirtualImeInput(extra);
    const wchar_t letter = character >= L'a' && character <= L'z'
        ? static_cast<wchar_t>(character - L'a' + L'A')
        : character;
    if (tag != kVirtualImeInputTag || !editing || session != activeSession ||
        letter < L'A' || letter > L'Z') return false;
    return (releasedLetters & (1u << (letter - L'A'))) != 0u;
}

// 输入法候选词快照（由窗口线程写入，渲染线程只读消费）
// IME candidate-list snapshot (written on the window thread, read-only on the render thread)
struct ImeCandidateSnapshot {
    // 候选窗是否处于激活可见状态
    // Whether the candidate popup is currently active and visible
    bool                     visible = false;
    // 当前页的候选词列表，虚拟键盘可附加预读词条（UTF-8）。
    // Current candidate page with optional prefetched entries for the virtual keyboard (UTF-8).
    std::vector<std::string> candidates;
    // 候选条可显示原生页之后的一整批词，并通过绝对索引继续翻页。
    // The candidate strip may show a complete batch beyond the native page and continue paging by absolute index.
    bool                     expanded = false;
    // 快照编号拒绝过期补取请求；读取失败或到达末尾后停止补取，直到输入法更新候选。
    // Snapshot revisions reject stale refill requests; read failures and list exhaustion stop refills until the IME updates candidates.
    std::uint32_t            revision = 0;
    bool                     canLoadMore = true;
    // 当前页内高亮选中的索引（0-based）
    // Highlighted selection index within the current page (0-based)
    std::uint32_t            selectedInPage = 0;
    // 全部候选词总数
    // Total number of candidates across all pages
    std::uint32_t            totalCount = 0;
    // 当前页起始索引（0-based）
    // Start index of the current page (0-based)
    std::uint32_t            pageStart = 0;
    // 当前页序号（0-based）与总页数
    // Current page index (0-based) and total page count
    std::uint32_t            pageIndex = 0;
    std::uint32_t            pageCount = 1;
    // 输入法确认的绝对选中索引及读取时刻的浏览位置。
    // IME-confirmed absolute selection and the browse position when it was read.
    std::uint32_t            selection = 0;
    std::uint32_t            visitedSelection = 0;
    bool                     selectionKnown = false;
    // TSF 提供的读音/预编辑串（可选，用于部分输入法兜底）
    // Optional reading/pre-edit string from TSF (fallback for certain IMEs)
    std::string              readingUtf8;
    // 数据来源是否来自 TSF（否则为 IMM32 兜底）
    // Whether the data came from TSF (otherwise IMM32 fallback)
    bool                     fromTsf = false;
};

// 系统输入配置快照，不把 COM 对象传给渲染线程。
// System input profile snapshots never pass COM objects to the render thread.
struct InputMethodChoice {
    std::uint32_t id = 0;
    std::wstring name;
    bool ime = false;
    bool active = false;
};

// TSF UI-Less 管理器：仅在游戏窗口线程初始化、激活与销毁，确保 COM 单线程套间亲和性
// TSF UI-Less manager: initialized, activated and destroyed strictly on the game window thread to preserve COM STA affinity
class TsfImeManager {
public:
    // 单例访问器
    // Singleton accessor
    static TsfImeManager& Instance();

    // 在游戏窗口线程上初始化 TSF UI-Less 监听（可安全重复调用）
    // Initialize TSF UI-Less sink on the game window thread (safe to call repeatedly)
    void EnsureAttachedOnWindowThread(HWND hwnd);

    // 在游戏窗口线程上卸载 TSF UI-Less 监听并释放 COM 对象
    // Detach TSF UI-Less sink and release COM objects on the game window thread
    void DetachOnWindowThread();

    // 设置是否处于文本编辑态（仅在编辑态下隐藏系统候选窗并采集候选词，避免影响游戏自身聊天框）
    // Set whether overlay text editing is active (suppress native candidate UI only while editing, never affecting in-game chat)
    void SetEditingActive(bool active);

    // 获取最新候选词快照（线程安全，供渲染线程每帧调用）
    // Fetch the latest candidate snapshot (thread-safe, called per frame from the render thread)
    ImeCandidateSnapshot GetSnapshot() const;

    // 当前是否已由 TSF 采集到活跃候选词
    // Whether TSF currently holds active candidates
    bool HasActiveTsfCandidates() const;
    // 输入法连接是否已完成；渲染线程仅读取缓存，窗口线程负责按键与候选。
    // Whether the IME connection is ready; the render thread reads cached data while the window thread owns keys and candidate reads.
    bool IsAttached() const noexcept { return m_attached.load(std::memory_order_acquire); }

    // 写入 IMM32 兜底候选词（当 TSF 未提供候选词时，兼容纯 IMM32 输入法）
    // Store IMM32 fallback candidates (supports pure-IMM32 IMEs when TSF provides no candidates)
    void SetImmFallbackSnapshot(const ImeCandidateSnapshot& snap);

    // 清空当前候选词快照
    // Clear the current candidate snapshot
    void ClearSnapshot();

    // 虚拟键盘使用独立 TSF 文档；按键、候选行为与文档生命周期都在窗口线程执行。
    // The virtual keyboard uses its own TSF document; keys, candidates and document lifetime run on the window thread.
    bool ActivateInstalledImeOnWindowThread();
    void RefreshInputMethodsOnWindowThread();
    bool ActivateInputMethodOnWindowThread(std::uint32_t id);
    std::vector<InputMethodChoice> GetInputMethods() const;
    bool ProcessVirtualKey(HWND window, UINT key, bool shift,
        const std::function<void(const std::wstring&, LONG, const std::wstring&, bool)>& update, std::uint32_t session);
    bool ChangeCandidatePageOnWindowThread(int direction);
    bool SelectCandidateOnWindowThread(std::uint32_t absoluteIndex, std::uint32_t session = 0);
    // 结束虚拟输入并恢复此前的文档关联与焦点；恢复未完成时保留状态供重试并返回 false。
    // End virtual input and restore the previous association and focus; incomplete restores keep state and return false.
    bool EndVirtualInputOnWindowThread();
    void SetVirtualCaretOnWindowThread(RECT caret);
    // 原生候选元素在本会话继续由系统绘制，后续更新不得再次发布叠加候选。
    // A native candidate element remains system drawn for this session, so later updates must not republish overlay candidates.
    bool IsNativeUIElement(DWORD id) const noexcept;


private:
    TsfImeManager() = default;
    ~TsfImeManager();

    struct Impl;
    Impl*                        m_impl = nullptr;
    std::atomic<bool>            m_editingActive{false};
    std::atomic<bool>            m_attached{false};
    mutable std::mutex           m_snapshotMutex;
    ImeCandidateSnapshot         m_snapshot{};
    std::uint32_t                m_snapshotRevision = 0;
    std::vector<InputMethodChoice> m_inputMethods;
};

} // namespace cmm
