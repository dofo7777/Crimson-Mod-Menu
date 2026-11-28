#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <functional>

// 本文件：TSF UI-Less 输入法候选词采集器声明 —— 在游戏窗口线程拦截微软拼音、搜狗、微信/QQ 与 Rime 等输入法的候选词列表
// This file: declares the TSF UI-Less IME candidate collector — captures candidate lists from Microsoft Pinyin, Sogou, WeChat/QQ and Rime on the game window thread.

namespace cmm {

// 系统输入配置变化由 TSF 通知窗口线程，再发布给渲染线程。
// TSF notifies the window thread of input profile changes before publishing to the render thread.
inline constexpr UINT kMsgSystemInputMethodChanged = WM_APP + 0x439;
inline constexpr ULONG_PTR kVirtualImeInputTag = 0x434D4D49;
inline bool IsVirtualImeInput(LPARAM extra) { return (static_cast<ULONG_PTR>(extra) & 0xFFFFFFFFu) == kVirtualImeInputTag; }

// 输入法候选词快照（由窗口线程写入，渲染线程只读消费）
// IME candidate-list snapshot (written on the window thread, read-only on the render thread)
struct ImeCandidateSnapshot {
    // 候选窗是否处于激活可见状态
    // Whether the candidate popup is currently active and visible
    bool                     visible = false;
    // 当前页的候选词列表，虚拟键盘可附加预读词条（UTF-8）。
    // Current candidate page with optional prefetched entries for the virtual keyboard (UTF-8).
    std::vector<std::string> candidates;
    // 虚拟键盘可显示原生页之后的候选，并通过绝对索引继续翻页。
    // The virtual keyboard may show candidates beyond the native page and continue paging by absolute index.
    bool                     expanded = false;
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
    bool SelectCandidateOnWindowThread(std::uint32_t absoluteIndex);
    bool BrowseCandidateOnWindowThread(std::uint32_t absoluteIndex);
    void EndVirtualInputOnWindowThread();
    void SetVirtualCaretOnWindowThread(RECT caret);


private:
    TsfImeManager() = default;
    ~TsfImeManager();

    struct Impl;
    Impl*                        m_impl = nullptr;
    std::atomic<bool>            m_editingActive{false};
    mutable std::mutex           m_snapshotMutex;
    ImeCandidateSnapshot         m_snapshot{};
    std::vector<InputMethodChoice> m_inputMethods;
};

} // namespace cmm
