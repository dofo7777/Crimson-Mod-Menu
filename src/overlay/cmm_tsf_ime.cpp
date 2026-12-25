// cmm_tsf_ime.cpp — TSF UI-Less 输入法候选词采集实现（支持微软拼音、搜狗、微信/QQ、Rime/小狼毫，失败时安全放行系统候选窗）
// cmm_tsf_ime.cpp — TSF UI-Less IME candidate collector implementation (supports Microsoft Pinyin, Sogou, WeChat/QQ, Rime/Weasel with fail-open native fallback)
#include "cmm_tsf_ime.h"
#include "cmm_ime_candidates.h"
#include "ui/cmm_ui_model.h"
// 在此翻译单元实例化 SDK 的文本属性 GUID，其他文件只引用声明。
// Instantiate SDK text-attribute GUIDs in this translation unit; other files only use declarations.
#include <initguid.h>
#include "cmm_ime_text_store.h"
#include "../core/cmm_log.h"

#include <msctf.h>
#include <objbase.h>
#include <oleauto.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <limits>
#include <vector>
#include <unordered_set>

namespace cmm {
namespace {

// 每页最多采集的候选词数量上限（有界防止异常输入法返回超大列表）
// Upper bound on candidates collected per page (bounded against misbehaving IMEs)
constexpr std::uint32_t kMaxCandidatesPerPage = 16u;
// 默认每页候选词数（当输入法未实现 GetPageIndex 时回退使用）
// Default page size when an IME does not implement GetPageIndex
constexpr std::uint32_t kDefaultPageSize = 9u;
// 候选条每个词的左右内边距，与绘制使用的实际字宽保持一致。
// Candidate-strip item inset on both sides, matching the measured label width used by drawing.
constexpr float kKeyboardCandidateInset = 4.0f;
// 候选条相邻词之间的固定空隙，与虚拟键盘布局共享。
// Fixed gap between strip items, shared with the virtual-keyboard layout.
constexpr float kKeyboardCandidateGap = 8.0f;


bool SameInputProfile(const TF_INPUTPROCESSORPROFILE& left, const TF_INPUTPROCESSORPROFILE& right) {
    return left.dwProfileType == right.dwProfileType && left.langid == right.langid &&
        (left.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR
            ? left.clsid == right.clsid && left.guidProfile == right.guidProfile : left.hkl == right.hkl);
}

// 键盘变体名称来自 Windows 布局注册信息和本地化资源，与同一语言的其他键盘保持可区分。
// Keyboard variant names come from Windows layout registration and localized resources, distinguishing layouts in the same language.
std::wstring KeyboardLayoutName(HKL layout) {
    constexpr auto root = L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts";
    const auto device = HIWORD(reinterpret_cast<ULONG_PTR>(layout));
    wchar_t key[16]{};
    swprintf_s(key, L"%08X", device);
    if ((device & 0xF000) == 0xF000) {
        HKEY layouts = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, root, 0, KEY_READ, &layouts) != ERROR_SUCCESS) return {};
        bool found = false;
        for (DWORD index = 0; !found; ++index) {
            DWORD length = 16;
            if (RegEnumKeyExW(layouts, index, key, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            wchar_t id[16]{}; DWORD bytes = sizeof(id);
            found = RegGetValueW(layouts, key, L"Layout Id", RRF_RT_REG_SZ, nullptr, id, &bytes) == ERROR_SUCCESS &&
                wcstoul(id, nullptr, 16) == (device & 0x0FFF);
        }
        RegCloseKey(layouts);
        if (!found) return {};
    }
    const std::wstring path = std::wstring(root) + L"\\" + key;
    wchar_t value[512]{}, localized[512]{}; DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path.c_str(), L"Layout Display Name", RRF_RT_REG_SZ, nullptr, value, &bytes) == ERROR_SUCCESS &&
        SUCCEEDED(SHLoadIndirectString(value, localized, 512, nullptr))) return localized;
    bytes = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path.c_str(), L"Layout Text", RRF_RT_REG_SZ, nullptr, value, &bytes) == ERROR_SUCCESS) return value;
    return {};
}

// 微软输入法需要 Windows 的完整按键预处理；标记来源让叠加层保留手柄设备状态。
// Microsoft IME requires Windows keystroke preprocessing; tagged input lets the overlay retain the gamepad device state.
bool SendSystemImeKey(HWND window, UINT key, bool shift, std::uint32_t session) {
    if (GetForegroundWindow() != window || GetFocus() != window) return false;
    INPUT events[4]{};
    UINT count = 0;
    const auto append = [&](WORD vk, bool release) {
        auto& event = events[count++];
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = vk;
        const auto scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        event.ki.wScan = static_cast<WORD>(scan & 0xff);
        event.ki.dwFlags = release ? KEYEVENTF_KEYUP : 0;
        if ((scan & 0xff00) == 0xe000) event.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        event.ki.dwExtraInfo = kVirtualImeInputTag | (static_cast<ULONG_PTR>(session) << 32);
    };
    const bool addShift = shift && !(GetAsyncKeyState(VK_SHIFT) & 0x8000);
    if (addShift) append(VK_SHIFT, false);
    append(static_cast<WORD>(key), false);
    append(static_cast<WORD>(key), true);
    if (addShift) append(VK_SHIFT, true);
    return SendInput(count, events, sizeof(INPUT)) == count;
}

// 宽字符串转 UTF-8
// Convert wide string to UTF-8
std::string BstrToUtf8(BSTR bstr) {
    if (!bstr) return {};
    const UINT wlen = SysStringLen(bstr);
    if (wlen == 0) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, bstr, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, bstr, static_cast<int>(wlen), out.data(), bytes, nullptr, nullptr);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

// 匿名命名空间结束。
// End anonymous namespace.
}

bool ime::ExtractCandidateSnapshot(ITfCandidateListUIElement* candElem, ImeCandidateSnapshot& outSnap) {
    if (!candElem) return false;
    UINT count = 0;
    if (FAILED(candElem->GetCount(&count)) || count == 0) {
        // 严格兜底：词数为 0 或读取失败时返回 false，确保 BeginUIElement 放行 *pbShow = TRUE（兼容 Wine / Steam Deck / 异常第三方输入法）
        // Strict fail-open: return false when count == 0 or read fails so BeginUIElement keeps *pbShow = TRUE (Wine / Steam Deck / third-party IME safety)
        return false;
    }

    UINT selection = 0;
    UINT visitedSelection = 0;
    const HRESULT selectionResult = candElem->GetSelection(&selection);
    if (FAILED(selectionResult)) {
        selection = 0;
        visitedSelection = 0;
    } else {
        visitedSelection = selection;
    }

    UINT currentPage = 0;
    if (FAILED(candElem->GetCurrentPage(&currentPage))) {
        currentPage = 0;
    }

    UINT pageStart = 0;
    UINT pageEnd = count;
    UINT totalPages = 1;

    // 读取分页表（微软拼音完整支持；部分第三方输入法可能返回失败或 0 页，此时按固定每页 9 项兜底）
    // Read page index table (fully supported by Microsoft Pinyin; fallback to 9-per-page for third-party IMEs that omit it)
    UINT pageCount = 0;
    const HRESULT pageResult = candElem->GetPageIndex(nullptr, 0, &pageCount);
    bool validPages = false;
    if ((SUCCEEDED(pageResult) || pageResult == E_NOT_SUFFICIENT_BUFFER) && pageCount > 0 && pageCount <= 256u) {
        std::vector<UINT> pageIndices(pageCount, 0u);
        UINT fetched = pageCount;
        if (SUCCEEDED(candElem->GetPageIndex(pageIndices.data(), pageCount, &fetched)) && fetched > 0 && fetched <= pageCount &&
            pageIndices.front() == 0 && pageIndices[fetched - 1] < count &&
            std::adjacent_find(pageIndices.begin(), pageIndices.begin() + fetched, std::greater_equal<UINT>()) == pageIndices.begin() + fetched) {
            validPages = true;
            totalPages = fetched;
            if (currentPage >= fetched) currentPage = fetched - 1;
            pageStart = pageIndices[currentPage];
            pageEnd = (currentPage + 1 < fetched) ? pageIndices[currentPage + 1] : count;
        }
    }
    if (!validPages) {
        selection = std::min(selection, count - 1);
        totalPages = 1u + (count - 1u) / kDefaultPageSize;
        currentPage = selection / kDefaultPageSize;
        pageStart = currentPage * kDefaultPageSize;
        pageEnd = pageStart + std::min(count - pageStart, kDefaultPageSize);
    }

    if (pageStart > count) pageStart = 0;
    if (pageEnd > count) pageEnd = count;
    if (pageEnd < pageStart) pageEnd = pageStart;
    if (pageEnd - pageStart > kMaxCandidatesPerPage) {
        pageEnd = pageStart + kMaxCandidatesPerPage;
    }

    outSnap.candidates.clear();
    outSnap.candidates.reserve(pageEnd - pageStart);
    for (UINT i = pageStart; i < pageEnd; ++i) {
        BSTR bstr = nullptr;
        if (SUCCEEDED(candElem->GetString(i, &bstr)) && bstr != nullptr) {
            outSnap.candidates.push_back(BstrToUtf8(bstr));
            SysFreeString(bstr);
        } else {
            if (bstr) SysFreeString(bstr);
            // 逐条读取失败时放弃隐藏原生候选窗（防止某些搜狗/Rime 特殊状态下出现空壳候选框）
            // Abort hiding the native UI if item reading fails (prevents blank boxes on buggy third-party IME states)
            return false;
        }
    }

    outSnap.totalCount = count;
    outSnap.pageStart = pageStart;
    outSnap.expanded = false;
    outSnap.canLoadMore = pageEnd < count;
    outSnap.pageIndex = currentPage;
    outSnap.pageCount = std::max(1u, totalPages);
    outSnap.selectedInPage = (selection >= pageStart && selection - pageStart < outSnap.candidates.size()) ? (selection - pageStart) : 0u;
    outSnap.visible = !outSnap.candidates.empty();
    outSnap.fromTsf = true;
    // 记录输入法确认的绝对选中项与已访问位置；显示批次不会改变输入法自身的高亮。
    // Record the IME-confirmed absolute selection and visited position; display batches do not alter the IME's own highlight.
    outSnap.selection = selection;
    outSnap.visitedSelection = visitedSelection;
    outSnap.selectionKnown = SUCCEEDED(selectionResult);
    return true;
}

float ime::KeyboardCandidateInset() noexcept {
    return kKeyboardCandidateInset;
}

float ime::KeyboardCandidateGap() noexcept {
    return kKeyboardCandidateGap;
}

// TSF 内部 COM 状态与 ITfUIElementSink 接收器
// Internal COM state and ITfUIElementSink receiver for TSF
struct TsfImeManager::Impl final : public ITfUIElementSink, public ITfInputProcessorProfileActivationSink {
    TsfImeManager*       owner = nullptr;
    std::atomic<LONG>    refCount{1};
    bool                 comInitializedByUs = false;
    bool                 activatedByUs = false;
    DWORD                windowThreadId = 0;
    TfClientId           clientId = TF_CLIENTID_NULL;
    ITfThreadMgrEx*      threadMgrEx = nullptr;
    ITfUIElementMgr*     uiElemMgr = nullptr;
    ITfSource*           source = nullptr;
    DWORD                sinkCookie = TF_INVALID_COOKIE;
    DWORD                profileSinkCookie = TF_INVALID_COOKIE;
    HWND                 hostWindow = nullptr;
    DWORD                activeCandidateId = TF_INVALID_UIELEMENTID;
    DWORD                activeReadingId = TF_INVALID_UIELEMENTID;
    ITfDocumentMgr*       virtualDocument = nullptr;
    ITfDocumentMgr*       previousFocus = nullptr;
    ITfContext*           virtualContext = nullptr;
    ImeTextStore*         virtualStore = nullptr;
    ITfDocumentMgr*       previousAssociation = nullptr;
    HWND                 virtualWindow = nullptr;
    std::uint32_t        virtualSession = 0;
    bool                focusChanged = false;
    bool                endingVirtualInput = false;
    std::unordered_set<DWORD> nativeElements;
    std::vector<TF_INPUTPROCESSORPROFILE> inputProfiles;
    std::vector<std::uint32_t> profileIds;
    std::uint32_t nextProfileId = 0;

    explicit Impl(TsfImeManager* o) : owner(o) {}

    bool IsNativeElement(DWORD id) const noexcept {
        return nativeElements.contains(id);
    }

    // IUnknown 接口实现
    // IUnknown implementation
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_INVALIDARG;
        *ppvObj = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfUIElementSink)) {
            *ppvObj = static_cast<ITfUIElementSink*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == __uuidof(ITfInputProcessorProfileActivationSink)) {
            *ppvObj = static_cast<ITfInputProcessorProfileActivationSink*>(this);
            AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) {
            delete this;
        }
        return static_cast<ULONG>(r);
    }

    // 刷新候选词或读音 UI 元素数据；返回 true 表示已成功接管并可隐藏系统原生候选窗
    // Refresh candidate or reading UI element data; returns true when successfully captured and native UI may be hidden
    bool RefreshElement(DWORD dwUIElementId, bool isBegin) {
        if (!uiElemMgr || !owner) return false;
        if (!isBegin && nativeElements.contains(dwUIElementId)) return false;
        ITfUIElement* elem = nullptr;
        if (FAILED(uiElemMgr->GetUIElement(dwUIElementId, &elem)) || !elem) {
            return false;
        }

        bool captured = false;

        // 1. 优先尝试 ITfCandidateListUIElement（微软拼音 / 搜狗 / 微信 / QQ / Rime 标准候选词接口）
        // 1. Try ITfCandidateListUIElement first (standard candidate interface for MS Pinyin / Sogou / WeChat / QQ / Rime)
        ITfCandidateListUIElement* candElem = nullptr;
        if (SUCCEEDED(elem->QueryInterface(IID_ITfCandidateListUIElement, reinterpret_cast<void**>(&candElem))) && candElem) {
            ImeCandidateSnapshot snap{};
            if (ime::ExtractCandidateSnapshot(candElem, snap)) {
                activeCandidateId = dwUIElementId;
                std::lock_guard<std::mutex> lock(owner->m_snapshotMutex);
                snap.readingUtf8 = owner->m_snapshot.readingUtf8;
                snap.revision = ++owner->m_snapshotRevision;
                owner->m_snapshot = std::move(snap);
                captured = true;
            }
            candElem->Release();
        }

        // 2. 尝试 ITfReadingInformationUIElement（注音/仓颉/部分输入法的读音串）
        // 2. Try ITfReadingInformationUIElement (reading string for Zhuyin/Cangjie/etc.)
        if (!captured) {
            ITfReadingInformationUIElement* readElem = nullptr;
            if (SUCCEEDED(elem->QueryInterface(IID_ITfReadingInformationUIElement, reinterpret_cast<void**>(&readElem))) && readElem) {
                BSTR bstr = nullptr;
                if (SUCCEEDED(readElem->GetString(&bstr))) {
                    const std::string reading = BstrToUtf8(bstr);
                    if (bstr) SysFreeString(bstr);
                    if (!reading.empty()) {
                        activeReadingId = dwUIElementId;
                        std::lock_guard<std::mutex> lock(owner->m_snapshotMutex);
                        owner->m_snapshot.readingUtf8 = reading;
                        owner->m_snapshot.fromTsf = true;
                        captured = true;
                    }
                }
                readElem->Release();
            }
        }

        elem->Release();
        return captured;
    }

    // ITfUIElementSink::BeginUIElement — 仅在菜单文本编辑态且成功接管数据时返回 *pbShow = FALSE
    // ITfUIElementSink::BeginUIElement — set *pbShow = FALSE only while editing in our overlay and capture succeeded
    HRESULT STDMETHODCALLTYPE BeginUIElement(DWORD dwUIElementId, BOOL* pbShow) override {
        if (!pbShow) return E_INVALIDARG;
        if (!owner || !owner->m_editingActive.load(std::memory_order_acquire)) {
            *pbShow = TRUE;
            return S_OK;
        }
        const bool ok = RefreshElement(dwUIElementId, true);
        // 已放行的原生窗口在本会话中继续由系统显示，避免后续更新再绘制一个叠加候选窗。
        // Keep an allowed native window under system control for this session to avoid a duplicate overlay on later updates.
        if (!ok) nativeElements.insert(dwUIElementId);
        else nativeElements.erase(dwUIElementId);
        *pbShow = ok ? FALSE : TRUE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnActivated(DWORD, LANGID, REFCLSID, REFGUID category, REFGUID, HKL, DWORD flags) override {
        if (hostWindow && category == GUID_TFCAT_TIP_KEYBOARD && (flags & TF_IPSINK_FLAG_ACTIVE))
            PostMessageW(hostWindow, kMsgSystemInputMethodChanged, 0, 0);
        return S_OK;
    }

    // ITfUIElementSink::UpdateUIElement — 候选词翻页、云候选更新或拼音变化时同步刷新
    // ITfUIElementSink::UpdateUIElement — sync refresh on page change, cloud candidates or composition updates
    HRESULT STDMETHODCALLTYPE UpdateUIElement(DWORD dwUIElementId) override {
        if (!owner || !owner->m_editingActive.load(std::memory_order_acquire) ||
            IsNativeElement(dwUIElementId)) {
            return S_OK;
        }
        if (RefreshElement(dwUIElementId, false)) return S_OK;
        // 更新采集失败：活动快照可能已过期，使其失效并清除可见状态，同时把该元素标记回原生绘制。
        // The update capture failed: invalidate the possibly stale snapshot, clear its visible state, mark it native.
        // 避免持续显示已经过期的候选内容。
        // This keeps expired candidates from continuing to show.
        const bool candidateInvalidated = dwUIElementId == activeCandidateId;
        const bool readingInvalidated = dwUIElementId == activeReadingId;
        if (candidateInvalidated) activeCandidateId = TF_INVALID_UIELEMENTID;
        if (readingInvalidated) activeReadingId = TF_INVALID_UIELEMENTID;
        if (!candidateInvalidated && !readingInvalidated) return S_OK;
        nativeElements.insert(dwUIElementId);
        std::lock_guard<std::mutex> lock(owner->m_snapshotMutex);
        owner->m_snapshot.revision = ++owner->m_snapshotRevision;
        if (candidateInvalidated) {
            owner->m_snapshot.visible = false;
            owner->m_snapshot.candidates.clear();
            owner->m_snapshot.totalCount = 0;
            owner->m_snapshot.selectedInPage = 0;
            owner->m_snapshot.pageStart = 0;
            owner->m_snapshot.pageIndex = 0;
            owner->m_snapshot.pageCount = 1;
        }
        if (readingInvalidated) owner->m_snapshot.readingUtf8.clear();
        return S_OK;
    }

    // ITfUIElementSink::EndUIElement — 候选会话结束时清空对应快照
    // ITfUIElementSink::EndUIElement — clear corresponding snapshot when the candidate session ends
    HRESULT STDMETHODCALLTYPE EndUIElement(DWORD dwUIElementId) override {
        nativeElements.erase(dwUIElementId);
        if (!owner) return S_OK;
        std::lock_guard<std::mutex> lock(owner->m_snapshotMutex);
        if (dwUIElementId == activeCandidateId) {
            activeCandidateId = TF_INVALID_UIELEMENTID;
            owner->m_snapshot.revision = ++owner->m_snapshotRevision;
            owner->m_snapshot.visible = false;
            owner->m_snapshot.candidates.clear();
            owner->m_snapshot.totalCount = 0;
            owner->m_snapshot.selectedInPage = 0;
            owner->m_snapshot.pageStart = 0;
            owner->m_snapshot.pageIndex = 0;
            owner->m_snapshot.pageCount = 1;
        }
        if (dwUIElementId == activeReadingId) {
            activeReadingId = TF_INVALID_UIELEMENTID;
            owner->m_snapshot.readingUtf8.clear();
        }
        return S_OK;
    }
};

TsfImeManager& TsfImeManager::Instance() {
    static auto* s_instance = new TsfImeManager;
    return *s_instance;
}

bool TsfImeManager::IsNativeUIElement(DWORD id) const noexcept {
    return m_impl && m_impl->IsNativeElement(id);
}

TsfImeManager::~TsfImeManager() {
    // 若析构时仍未释放，仅在同线程上清理以避免跨线程释放 COM
    // If still attached at destruction, only detach on the owning thread to avoid cross-thread COM release
    if (m_impl && m_impl->windowThreadId == GetCurrentThreadId()) {
        DetachOnWindowThread();
    }
}

void TsfImeManager::EnsureAttachedOnWindowThread(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return;
    if (m_impl && m_impl->sinkCookie != TF_INVALID_COOKIE) return;

    const DWORD tid = GetCurrentThreadId();
    auto* impl = new Impl(this);
    impl->windowThreadId = tid;
    impl->hostWindow = hwnd;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (hrCo == S_OK || hrCo == S_FALSE) {
        impl->comInitializedByUs = true;
    } else {
        LogWarn("TSF IME: CoInitializeEx failed (hr=0x%08X)", static_cast<unsigned>(hrCo));
        impl->Release();
        return;
    }

    // 复用窗口线程当前的 TSF 管理器，保证文档与按键进入同一个输入法会话。
    // Reuse the window thread's TSF manager so documents and keystrokes belong to the same IME session.
    const HMODULE tsfModule = LoadLibraryW(L"msctf.dll");
    using ThreadManagerFn = HRESULT(WINAPI*)(ITfThreadMgr**);
    const auto getManager = reinterpret_cast<ThreadManagerFn>(GetProcAddress(tsfModule, "TF_GetThreadMgr"));
    const auto createManager = reinterpret_cast<ThreadManagerFn>(GetProcAddress(tsfModule, "TF_CreateThreadMgr"));
    ITfThreadMgr* threadManager = nullptr;
    HRESULT hr = getManager ? getManager(&threadManager) : E_NOINTERFACE;
    if (!threadManager && createManager) hr = createManager(&threadManager);
    if (threadManager) {
        hr = threadManager->QueryInterface(IID_ITfThreadMgrEx, reinterpret_cast<void**>(&impl->threadMgrEx));
        threadManager->Release();
    }
    if (tsfModule) FreeLibrary(tsfModule);
    if (FAILED(hr) || !impl->threadMgrEx) {
        LogWarn("TSF IME: CoCreateInstance(ITfThreadMgrEx) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        if (impl->comInitializedByUs) CoUninitialize();
        impl->Release();
        return;
    }

    hr = impl->threadMgrEx->ActivateEx(&impl->clientId, TF_TMAE_UIELEMENTENABLEDONLY);
    if (FAILED(hr)) {
        LogWarn("TSF IME: ActivateEx(TF_TMAE_UIELEMENTENABLEDONLY) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        impl->threadMgrEx->Release();
        impl->threadMgrEx = nullptr;
        if (impl->comInitializedByUs) CoUninitialize();
        impl->Release();
        return;
    }
    impl->activatedByUs = true;

    hr = impl->threadMgrEx->QueryInterface(IID_ITfUIElementMgr, reinterpret_cast<void**>(&impl->uiElemMgr));
    if (FAILED(hr) || !impl->uiElemMgr) {
        LogWarn("TSF IME: QueryInterface(ITfUIElementMgr) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        impl->threadMgrEx->Deactivate();
        impl->threadMgrEx->Release();
        if (impl->comInitializedByUs) CoUninitialize();
        impl->Release();
        return;
    }

    hr = impl->uiElemMgr->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&impl->source));
    if (FAILED(hr) || !impl->source) {
        LogWarn("TSF IME: QueryInterface(ITfSource) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        impl->uiElemMgr->Release();
        impl->threadMgrEx->Deactivate();
        impl->threadMgrEx->Release();
        if (impl->comInitializedByUs) CoUninitialize();
        impl->Release();
        return;
    }

    hr = impl->source->AdviseSink(IID_ITfUIElementSink, static_cast<ITfUIElementSink*>(impl), &impl->sinkCookie);
    if (FAILED(hr) || impl->sinkCookie == TF_INVALID_COOKIE) {
        LogWarn("TSF IME: AdviseSink(IID_ITfUIElementSink) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        impl->source->Release();
        impl->uiElemMgr->Release();
        impl->threadMgrEx->Deactivate();
        impl->threadMgrEx->Release();
        if (impl->comInitializedByUs) CoUninitialize();
        impl->Release();
        return;
    }

    impl->source->AdviseSink(__uuidof(ITfInputProcessorProfileActivationSink),
        static_cast<ITfInputProcessorProfileActivationSink*>(impl), &impl->profileSinkCookie);
    m_impl = impl;
    m_attached.store(true, std::memory_order_release);
    LogInfo("TSF IME: UI-Less sink attached on window thread %lu (cookie=%lu)", tid, impl->sinkCookie);
}

void TsfImeManager::DetachOnWindowThread() {
    if (m_impl && m_impl->windowThreadId != GetCurrentThreadId()) return;
    // 恢复未完成时仍继续卸载（窗口可能正在销毁），保留的文档等对象随 impl 丢弃而泄漏。
    // Detach still proceeds when the restore is incomplete; retained objects leak when impl is dropped.
    // 属卸载边界的少量泄漏，换取不操作已失效的 COM 链路。
    // A small unload-boundary leak traded for never touching a dead COM chain.
    if (!EndVirtualInputOnWindowThread())
        LogWarn("TSF IME: detach proceeds with virtual input restore incomplete");
    ClearSnapshot();
    Impl* impl = m_impl;
    m_impl = nullptr;
    m_attached.store(false, std::memory_order_release);
    if (!impl) return;

    if (impl->source && impl->profileSinkCookie != TF_INVALID_COOKIE)
        impl->source->UnadviseSink(impl->profileSinkCookie);

    if (impl->source && impl->sinkCookie != TF_INVALID_COOKIE) {
        impl->source->UnadviseSink(impl->sinkCookie);
        impl->sinkCookie = TF_INVALID_COOKIE;
    }
    if (impl->source) {
        impl->source->Release();
        impl->source = nullptr;
    }
    if (impl->uiElemMgr) {
        impl->uiElemMgr->Release();
        impl->uiElemMgr = nullptr;
    }
    if (impl->threadMgrEx) {
        if (impl->activatedByUs) {
            impl->threadMgrEx->Deactivate();
            impl->activatedByUs = false;
        }
        impl->threadMgrEx->Release();
        impl->threadMgrEx = nullptr;
    }
    const bool uninit = impl->comInitializedByUs;
    impl->owner = nullptr;
    impl->Release();
    if (uninit) {
        CoUninitialize();
    }
}

std::vector<InputMethodChoice> TsfImeManager::GetInputMethods() const {
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    return m_inputMethods;
}

void TsfImeManager::RefreshInputMethodsOnWindowThread() {
    if (!m_impl) return;
    ITfInputProcessorProfiles* profiles = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        __uuidof(ITfInputProcessorProfiles), reinterpret_cast<void**>(&profiles))) || !profiles) return;
    ITfInputProcessorProfileMgr* manager = nullptr;
    if (FAILED(profiles->QueryInterface(__uuidof(ITfInputProcessorProfileMgr), reinterpret_cast<void**>(&manager))) || !manager) {
        profiles->Release(); return;
    }
    TF_INPUTPROCESSORPROFILE active{};
    manager->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active);
    std::vector<TF_INPUTPROCESSORPROFILE> nativeProfiles;
    std::vector<std::uint32_t> profileIds;
    std::vector<InputMethodChoice> choices;
    LANGID* languages = nullptr; ULONG count = 0;
    if (SUCCEEDED(profiles->GetLanguageList(&languages, &count)) && languages) {
        for (ULONG i = 0; i < count; ++i) {
            IEnumTfInputProcessorProfiles* entries = nullptr;
            if (FAILED(manager->EnumProfiles(languages[i], &entries)) || !entries) continue;
            TF_INPUTPROCESSORPROFILE profile{}; ULONG fetched = 0;
            while (entries->Next(1, &profile, &fetched) == S_OK) {
                if (!(profile.dwFlags & TF_IPP_FLAG_ENABLED)) continue;
                const bool ime = profile.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR;
                if (ime && profile.catid != GUID_TFCAT_TIP_KEYBOARD) continue;
                std::wstring name;
                if (ime) {
                    BSTR description = nullptr;
                    if (SUCCEEDED(profiles->GetLanguageProfileDescription(profile.clsid, profile.langid, profile.guidProfile, &description)) && description) {
                        name.assign(description, SysStringLen(description)); SysFreeString(description);
                    }
                } else {
                    wchar_t language[LOCALE_NAME_MAX_LENGTH]{};
                    LCIDToLocaleName(MAKELCID(profile.langid, SORT_DEFAULT), language, LOCALE_NAME_MAX_LENGTH, 0);
                    wchar_t description[256]{};
                    GetLocaleInfoEx(language, LOCALE_SLOCALIZEDDISPLAYNAME, description, 256);
                    name = description;
                    const auto layoutName = KeyboardLayoutName(profile.hkl);
                    if (!layoutName.empty()) name += L" · " + layoutName;
                }
                if (name.empty()) continue;
                const auto existing = std::find_if(m_impl->inputProfiles.begin(), m_impl->inputProfiles.end(),
                    [&](const auto& previous) { return SameInputProfile(previous, profile); });
                const auto id = existing == m_impl->inputProfiles.end() ? m_impl->nextProfileId++
                    : m_impl->profileIds[existing - m_impl->inputProfiles.begin()];
                choices.push_back({id, std::move(name), ime, SameInputProfile(profile, active)});
                nativeProfiles.push_back(profile);
                profileIds.push_back(id);
            }
            entries->Release();
        }
        CoTaskMemFree(languages);
    }
    manager->Release(); profiles->Release();
    m_impl->inputProfiles = std::move(nativeProfiles);
    m_impl->profileIds = std::move(profileIds);
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    m_inputMethods = std::move(choices);
}

bool TsfImeManager::ActivateInputMethodOnWindowThread(std::uint32_t id) {
    if (!m_impl) return false;
    const auto entry = std::find(m_impl->profileIds.begin(), m_impl->profileIds.end(), id);
    if (entry == m_impl->profileIds.end()) return false;
    const auto profile = m_impl->inputProfiles[entry - m_impl->profileIds.begin()];
    ITfInputProcessorProfiles* profiles = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        __uuidof(ITfInputProcessorProfiles), reinterpret_cast<void**>(&profiles))) || !profiles) return false;
    ITfInputProcessorProfileMgr* manager = nullptr;
    if (FAILED(profiles->QueryInterface(__uuidof(ITfInputProcessorProfileMgr), reinterpret_cast<void**>(&manager))) || !manager) {
        profiles->Release(); return false;
    }
    EndVirtualInputOnWindowThread();
    // ActivateProfile 要求当前输入语言匹配；先用系统接口切换语言，再激活具体配置。
    // ActivateProfile requires a matching input language; switch it through the system API before activating the specific profile.
    LANGID previousLanguage = 0;
    profiles->GetCurrentLanguage(&previousLanguage);
    if (previousLanguage != profile.langid && profiles->ChangeCurrentLanguage(profile.langid) != S_OK) {
        manager->Release(); profiles->Release(); return false;
    }
    const bool processor = profile.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR;
    const HRESULT result = manager->ActivateProfile(profile.dwProfileType, profile.langid, processor ? profile.clsid : CLSID{},
        processor ? profile.guidProfile : GUID{}, processor ? nullptr : profile.hkl, 0);
    if (result != S_OK && previousLanguage != profile.langid) profiles->ChangeCurrentLanguage(previousLanguage);
    manager->Release(); profiles->Release();
    RefreshInputMethodsOnWindowThread();
    return result == S_OK;
}

bool TsfImeManager::ActivateInstalledImeOnWindowThread() {
    RefreshInputMethodsOnWindowThread();
    const auto profiles = GetInputMethods();
    for (const auto& profile : profiles) if (profile.ime && profile.active) return ActivateInputMethodOnWindowThread(profile.id);
    for (const auto& profile : profiles) if (profile.ime) return ActivateInputMethodOnWindowThread(profile.id);
    return false;
}

bool TsfImeManager::ProcessVirtualKey(HWND window, UINT key, bool shift,
        const std::function<void(const std::wstring&, LONG, const std::wstring&, bool)>& update, std::uint32_t session) {
    EnsureAttachedOnWindowThread(window);
    if (!m_impl || m_impl->windowThreadId != GetCurrentThreadId() || m_impl->endingVirtualInput) return false;
    if (m_impl->virtualDocument && m_impl->virtualSession != session) EndVirtualInputOnWindowThread();
    auto& impl = *m_impl;
    if (!impl.virtualDocument) {
        impl.virtualSession = session;
        impl.virtualStore = new ImeTextStore(window, update);
        TfEditCookie cookie = 0;
        if (FAILED(impl.threadMgrEx->CreateDocumentMgr(&impl.virtualDocument)) || !impl.virtualDocument ||
            FAILED(impl.virtualDocument->CreateContext(impl.clientId, 0,
                static_cast<ITextStoreACP*>(impl.virtualStore), &impl.virtualContext, &cookie)) || !impl.virtualContext ||
            FAILED(impl.virtualDocument->Push(impl.virtualContext))) {
            EndVirtualInputOnWindowThread();
            return false;
        }
        if (FAILED(impl.threadMgrEx->GetFocus(&impl.previousFocus))) {
            EndVirtualInputOnWindowThread();
            return false;
        }
        if (FAILED(impl.threadMgrEx->AssociateFocus(window, impl.virtualDocument, &impl.previousAssociation))) {
            EndVirtualInputOnWindowThread();
            return false;
        }
        impl.virtualWindow = window;
        impl.focusChanged = true;
        if (FAILED(impl.threadMgrEx->SetFocus(impl.virtualDocument))) {
            EndVirtualInputOnWindowThread();
            return false;
        }
        ITfCompartmentMgr* modes = nullptr;
        if (SUCCEEDED(impl.threadMgrEx->QueryInterface(__uuidof(ITfCompartmentMgr), reinterpret_cast<void**>(&modes))) && modes) {
            for (const GUID& id : {GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION}) {
                ITfCompartment* mode = nullptr;
                if (SUCCEEDED(modes->GetCompartment(id, &mode)) && mode) {
                    VARIANT value{}; value.vt = VT_I4; value.lVal = 1;
                    mode->SetValue(impl.clientId, &value);
                    mode->Release();
                }
            }
            modes->Release();
        }
    }
    if (!key) return true;
    return SendSystemImeKey(window, key, shift, session);
}

bool TsfImeManager::ChangeCandidatePageOnWindowThread(int direction) {
    if (!m_impl || !m_impl->uiElemMgr || m_impl->activeCandidateId == TF_INVALID_UIELEMENTID) return false;
    if (m_impl->IsNativeElement(m_impl->activeCandidateId)) return false;
    ITfUIElement* element = nullptr;
    if (FAILED(m_impl->uiElemMgr->GetUIElement(m_impl->activeCandidateId, &element)) || !element) return false;
    ITfCandidateListUIElementBehavior* behavior = nullptr;
    HRESULT hr = element->QueryInterface(__uuidof(ITfCandidateListUIElementBehavior), reinterpret_cast<void**>(&behavior));
    element->Release();
    if (FAILED(hr) || !behavior) return false;
    UINT count = 0, page = 0;
    const HRESULT pagesResult = behavior->GetPageIndex(nullptr, 0, &count);
    hr = E_NOTIMPL;
    if ((SUCCEEDED(pagesResult) || pagesResult == E_NOT_SUFFICIENT_BUFFER) && count && count <= 256u &&
        SUCCEEDED(behavior->GetCurrentPage(&page)) && page < count) {
        std::vector<UINT> starts(count);
        UINT fetched = count;
        if (SUCCEEDED(behavior->GetPageIndex(starts.data(), count, &fetched)) && fetched && fetched <= count) {
            const int next = static_cast<int>(page) + direction;
            // 到达已知分页边界时让按键继续交给输入法，以便输入法按需生成更多词。
            // At a known page boundary, pass the key to the IME so it can generate more candidates on demand.
            if (next >= 0 && next < static_cast<int>(fetched)) hr = behavior->SetSelection(starts[next]);
        }
    }
    behavior->Release();
    if (SUCCEEDED(hr)) {
        m_impl->RefreshElement(m_impl->activeCandidateId, false);
    }
    return SUCCEEDED(hr);
}

bool TsfImeManager::SelectCandidateOnWindowThread(std::uint32_t absoluteIndex, std::uint32_t session) {
    if (!m_impl || !m_impl->uiElemMgr || m_impl->activeCandidateId == TF_INVALID_UIELEMENTID) return false;
    const auto snapshot = GetSnapshot();
    if (!snapshot.visible || absoluteIndex < snapshot.pageStart ||
        absoluteIndex - snapshot.pageStart >= snapshot.candidates.size()) {
        return false;
    }
    ITfUIElement* element = nullptr;
    if (FAILED(m_impl->uiElemMgr->GetUIElement(m_impl->activeCandidateId, &element)) || !element) return false;
    ITfCandidateListUIElementBehavior* behavior = nullptr;
    HRESULT hr = element->QueryInterface(__uuidof(ITfCandidateListUIElementBehavior), reinterpret_cast<void**>(&behavior));
    element->Release();
    if (SUCCEEDED(hr) && behavior) {
        hr=behavior->SetSelection(absoluteIndex);
        if (SUCCEEDED(hr)) hr=behavior->Finalize();
        behavior->Release();
        return SUCCEEDED(hr);
    }
    // 某些输入法只提供只读候选接口；将页内数字键交给当前 TSF 文档，绝不直接插入候选文本或建立新文档。
    // Some IMEs expose read-only candidates; pass a page digit to the current TSF document without inserting text or creating a document.
    const auto local=absoluteIndex-snapshot.pageStart;
    if (local>=9 || !m_impl->threadMgrEx) return false;
    return SendSystemImeKey(m_impl->hostWindow, '1' + local, false, m_impl->virtualStore ? m_impl->virtualSession : session);
}

void TsfImeManager::SetVirtualCaretOnWindowThread(RECT caret) {
    if (m_impl && m_impl->virtualStore) m_impl->virtualStore->SetCaret(caret);
}

bool TsfImeManager::EndVirtualInputOnWindowThread() {
    if (!m_impl || m_impl->windowThreadId != GetCurrentThreadId() || m_impl->endingVirtualInput) return true;
    auto& impl = *m_impl;
    impl.endingVirtualInput = true;
    // 先阻止提交，再结束 TSF 组合；解除文档关联后才清空文本存储。
    // Suppress commits before terminating TSF composition, then clear the store after detaching the document.
    if (impl.virtualStore) impl.virtualStore->CancelUpdates();
    if (impl.virtualContext) {
        Microsoft::WRL::ComPtr<ITfContextOwnerCompositionServices> compositions;
        if (SUCCEEDED(impl.virtualContext->QueryInterface(IID_PPV_ARGS(&compositions))) && compositions)
            compositions->TerminateComposition(nullptr);
    }
    ClearSnapshot();
    // 逐步检查恢复结果：关联或焦点尚未恢复时保留必要对象与恢复状态供下次重试。
    // Check each restore result; while association or focus is unrestored, keep objects and state for a retry.
    // 不再无条件释放 previousAssociation/previousFocus、Discard 文本存储并清空所有状态。
    // No more unconditional release of previousAssociation/previousFocus, store discard and state clearing.
    bool restorePending = false;
    if (impl.virtualDocument) {
        if (impl.virtualWindow) {
            ITfDocumentMgr* replaced = nullptr;
            const HRESULT hr = impl.threadMgrEx->AssociateFocus(impl.virtualWindow, impl.previousAssociation, &replaced);
            if (replaced) replaced->Release();
            if (SUCCEEDED(hr)) {
                impl.virtualWindow = nullptr;
            } else {
                LogWarn("TSF IME: AssociateFocus restore failed (hr=0x%08X); state retained for retry",
                        static_cast<unsigned>(hr));
                restorePending = true;
            }
        }
        if (impl.focusChanged) {
            if (!impl.previousFocus) {
                // 没有可恢复的焦点对象，视为已恢复，避免无意义的重试。
                // No focus object to restore; treat it as restored to avoid pointless retries.
                impl.focusChanged = false;
            } else {
                const HRESULT hr = impl.threadMgrEx->SetFocus(impl.previousFocus);
                if (SUCCEEDED(hr)) {
                    impl.focusChanged = false;
                } else {
                    LogWarn("TSF IME: SetFocus restore failed (hr=0x%08X); state retained for retry",
                            static_cast<unsigned>(hr));
                    restorePending = true;
                }
            }
        }
        const HRESULT popResult = impl.virtualDocument->Pop(TF_POPF_ALL);
        if (FAILED(popResult))
            LogWarn("TSF IME: document Pop failed (hr=0x%08X)", static_cast<unsigned>(popResult));
    }
    if (restorePending) {
        impl.endingVirtualInput = false;
        return false;
    }
    if (impl.virtualContext) { impl.virtualContext->Release(); impl.virtualContext = nullptr; }
    if (impl.virtualDocument) { impl.virtualDocument->Release(); impl.virtualDocument = nullptr; }
    if (impl.previousAssociation) { impl.previousAssociation->Release(); impl.previousAssociation = nullptr; }
    if (impl.previousFocus) { impl.previousFocus->Release(); impl.previousFocus = nullptr; }
    if (impl.virtualStore) { impl.virtualStore->Discard(); impl.virtualStore->Release(); impl.virtualStore = nullptr; }
    impl.focusChanged = false;
    impl.virtualSession = 0;
    impl.endingVirtualInput = false;
    return true;
}

void TsfImeManager::SetEditingActive(bool active) {
    m_editingActive.store(active, std::memory_order_release);
    if (!active) {
        ClearSnapshot();
    }
}

ImeCandidateSnapshot TsfImeManager::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    return m_snapshot;
}

bool TsfImeManager::HasActiveTsfCandidates() const {
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    return m_snapshot.fromTsf && m_snapshot.visible && !m_snapshot.candidates.empty();
}

void TsfImeManager::SetImmFallbackSnapshot(const ImeCandidateSnapshot& snap) {
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    // TSF 已采集到候选词时不覆盖
    // Do not overwrite when TSF already holds active candidates
    if (m_snapshot.fromTsf && m_snapshot.visible && !m_snapshot.candidates.empty()) {
        return;
    }
    m_snapshot = snap;
    m_snapshot.fromTsf = false;
    m_snapshot.revision = ++m_snapshotRevision;
}

void TsfImeManager::ClearSnapshot() {
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    m_snapshot = {};
    m_snapshot.revision = ++m_snapshotRevision;
}

} // namespace cmm
