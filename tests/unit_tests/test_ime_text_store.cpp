#include "overlay/cmm_ime_text_store.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_ime_candidates.h"
#include <cstdio>
#include <vector>
#include <imm.h>

#define IME_EXPECT(x) do { if (!(x)) { std::printf("[FAIL] IME line %d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
// 模拟短原生页、可索引长词库及延迟生成的候选，验证预读不会丢失原生页或错配绝对索引。
// Simulate short native pages, indexed dictionaries and lazy candidates to verify prefetch preserves native entries and absolute indices.
struct CandidateList final : ITfCandidateListUIElementBehavior {
    bool indexed = true;
    bool failPageTable = false;
    UINT count = 120, selection = 0, readable = 120;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(ITfCandidateListUIElement) &&
            !(indexed && iid == __uuidof(ITfCandidateListUIElementBehavior))) return E_NOINTERFACE;
        *out = static_cast<ITfCandidateListUIElementBehavior*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetDescription(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetGUID(GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Show(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsShown(BOOL* shown) override { *shown = FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD* flags) override { *flags = TF_CLUIE_COUNT; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCount(UINT* result) override { *result = count; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSelection(UINT* result) override { *result = selection; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetString(UINT index, BSTR* text) override {
        *text = nullptr;
        if (index >= count || index >= readable) return E_INVALIDARG;
        *text = SysAllocString(std::to_wstring(index).c_str());
        return *text ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetPageIndex(UINT* indices, UINT capacity, UINT* fetched) override {
        *fetched = (count + 4u) / 5u;
        if (!indices || capacity < *fetched) return E_NOT_SUFFICIENT_BUFFER;
        if (failPageTable) return E_FAIL;
        for (UINT i = 0; i < *fetched; ++i) indices[i] = i * 5u;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPageIndex(UINT*, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCurrentPage(UINT* page) override { *page = selection / 5u; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSelection(UINT index) override { selection = index; return S_OK; }
    HRESULT STDMETHODCALLTYPE Finalize() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Abort() override { return S_OK; }
};

// 模拟输入法协议验证真实文本存储的锁、组合、确认与取消边界。
// Exercise the real text store with the IME protocol to verify locks, composition, commit and cancellation boundaries.
struct StoreSink final : ITextStoreACPSink {
    ULONG refs = 1;
    std::function<HRESULT(DWORD)> grant;
    std::vector<TS_TEXTCHANGE> changes;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(ITextStoreACPSink)) return E_NOINTERFACE;
        *out = static_cast<ITextStoreACPSink*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE OnTextChange(DWORD, const TS_TEXTCHANGE* change) override { changes.push_back(*change); return S_OK; }
    HRESULT STDMETHODCALLTYPE OnSelectionChange() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnLayoutChange(TsLayoutCode, TsViewCookie) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStatusChange(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnAttrsChange(LONG, LONG, ULONG, const TS_ATTRID*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnLockGranted(DWORD flags) override { return grant(flags); }
    HRESULT STDMETHODCALLTYPE OnStartEditTransaction() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnEndEditTransaction() override { return S_OK; }
};
// 匿名命名空间结束。
// End anonymous namespace.
}

int TestImeTextStore() {
    CandidateList candidates;
    cmm::ImeCandidateSnapshot snapshot;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, false));
    IME_EXPECT(!snapshot.expanded && snapshot.candidates.size() == 5 && snapshot.pageCount == 24);
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    IME_EXPECT(snapshot.expanded && snapshot.candidates.size() == 64 && snapshot.candidates.back() == "63");
    candidates.selection = 23;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    IME_EXPECT(snapshot.pageStart == 23 && snapshot.selectedInPage == 0 && snapshot.candidates.front() == "23");
    candidates.selection = 119;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    IME_EXPECT(snapshot.candidates.size() == 1 && snapshot.candidates.front() == "119");
    candidates.selection = 0; candidates.readable = 5;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    IME_EXPECT(snapshot.candidates.size() == 5 && snapshot.visible);
    candidates.readable = 3;
    IME_EXPECT(!cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    candidates.readable = candidates.count; candidates.indexed = false;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, true));
    IME_EXPECT(!snapshot.expanded && snapshot.candidates.size() == 5);
    candidates.failPageTable = true;
    IME_EXPECT(cmm::ime::ExtractCandidateSnapshot(&candidates, snapshot, false));
    IME_EXPECT(snapshot.candidates.size() == 9 && snapshot.pageCount == 14);

    std::wstring preedit, committed;
    LONG caret = -1;
    bool active = false;
    StoreSink sink;
    auto* store = new cmm::ImeTextStore(nullptr, [&](const auto& text, LONG position, const auto& result, bool composing) {
        preedit = text; caret = position; committed += result; active = composing;
    });
    IME_EXPECT(store->AdviseSink(__uuidof(ITextStoreACPSink), &sink, TS_AS_ALL_SINKS) == S_OK);
    TS_TEXTCHANGE change{};
    IME_EXPECT(store->SetText(0, 0, 0, L"x", 1, &change) == TS_E_NOLOCK);
    HRESULT session = E_FAIL;
    bool accepted = false;
    sink.grant = [&](DWORD) {
        BOOL allow = FALSE;
        store->OnStartComposition(nullptr, &allow); accepted = allow != FALSE;
        return store->SetText(0, 0, 0, L"nihao", 5, &change);
    };
    IME_EXPECT(store->RequestLock(TS_LF_READWRITE | TS_LF_SYNC, &session) == S_OK && session == S_OK);
    IME_EXPECT(accepted && active && preedit == L"nihao" && caret == 5 && committed.empty());
    sink.grant = [&](DWORD) {
        WCHAR plain[8]{}; ULONG copied = 0; LONG next = -1;
        HRESULT result = store->GetText(0, -1, plain, 8, &copied, nullptr, 0, nullptr, &next);
        if (FAILED(result) || std::wstring(plain, copied) != L"nihao" || next != 5) return E_FAIL;
        TS_RUNINFO run{}; ULONG count = 0;
        result = store->GetText(0, -1, nullptr, 0, nullptr, &run, 1, &count, nullptr);
        return SUCCEEDED(result) && count == 1 && run.uCount == 5 ? S_OK : E_FAIL;
    };
    IME_EXPECT(store->RequestLock(TS_LF_READ, &session) == S_OK && session == S_OK);
    int grants = 0;
    HRESULT nestedSync = S_OK, nestedAsync = S_OK;
    sink.grant = [&](DWORD flags) {
        ++grants;
        if (grants == 1) {
            store->RequestLock(TS_LF_SYNC | TS_LF_READWRITE, &nestedSync);
            store->RequestLock(TS_LF_READWRITE, &nestedAsync);
            return S_OK;
        }
        if ((flags & TS_LF_READWRITE) != TS_LF_READWRITE) return E_FAIL;
        const HRESULT result = store->SetText(0, 0, 5, L"你好", 2, &change);
        store->OnEndComposition(nullptr);
        return result;
    };
    IME_EXPECT(store->RequestLock(TS_LF_READ, &session) == S_OK);
    IME_EXPECT(grants == 2 && nestedSync == TS_E_SYNCHRONOUS && nestedAsync == TS_S_ASYNC);
    IME_EXPECT(!active && preedit.empty() && committed == L"你好");
    IME_EXPECT(sink.changes.size() == 1 && sink.changes.back().acpOldEnd == 2 && sink.changes.back().acpNewEnd == 0);
    sink.grant = [&](DWORD) {
        LONG length = -1;
        store->GetEndACP(&length);
        if (length != 0) return E_FAIL;
        BOOL allow = FALSE;
        store->OnStartComposition(nullptr, &allow);
        return store->SetText(0, 0, 0, L"cancel", 6, &change);
    };
    IME_EXPECT(store->RequestLock(TS_LF_READWRITE, &session) == S_OK && session == S_OK);
    IME_EXPECT(preedit == L"cancel" && active);
    sink.grant = [&](DWORD) {
        store->SetText(0, 0, 6, nullptr, 0, &change);
        return store->OnEndComposition(nullptr);
    };
    IME_EXPECT(store->RequestLock(TS_LF_READWRITE, &session) == S_OK);
    IME_EXPECT(!active && preedit.empty() && committed == L"你好");
    IME_EXPECT(store->UnadviseSink(&sink) == S_OK && sink.refs == 1);
    store->Release();
    std::printf("[PASS] TestImeTextStore\n");
    return 0;
}

int TestVirtualInputQueue() {
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IME_EXPECT(SUCCEEDED(apartment));
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"CmmImeTestWindow";
    RegisterClassW(&windowClass);
    HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"CMM input test", WS_OVERLAPPEDWINDOW, 0, 0, 320, 160, nullptr, nullptr, windowClass.hInstance, nullptr);
    IME_EXPECT(window != nullptr);
    SetFocus(window);
    auto& input = cmm::OverlayInput::Instance();
    input.AttachToWindow(window);
    input.SetMenuOpen(true);
    input.SetTextEditing(true);
    auto pump = [&] {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
    };
    pump();

    // 字母开关键在文本编辑时输入字符而不关闭菜单；功能键开关键仍然生效。
    // A letter toggle key types while editing text instead of closing the menu; a function-key toggle still works.
    input.ConsumePendingActions(); input.ConsumeTextEditEvents();
    input.SetToggleBindings("M", "Back,LeftShoulder");
    SendMessageW(window, WM_KEYDOWN, 'M', 0);
    SendMessageW(window, WM_CHAR, L'm', 0);
    SendMessageW(window, WM_KEYUP, 'M', 0);
    const auto typedActions = input.ConsumePendingActions();
    IME_EXPECT(std::find(typedActions.begin(), typedActions.end(), cmm::OverlayAction::ToggleOpen) == typedActions.end());
    const auto typed = input.ConsumeTextEditEvents();
    IME_EXPECT(typed.keyEvents.size() == 1 && typed.keyEvents[0].text == "m");
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    SendMessageW(window, WM_KEYDOWN, VK_F5, 0);
    SendMessageW(window, WM_KEYUP, VK_F5, 0);
    const auto functionActions = input.ConsumePendingActions();
    IME_EXPECT(std::find(functionActions.begin(), functionActions.end(), cmm::OverlayAction::ToggleOpen) != functionActions.end());
    input.ConsumeTextEditEvents();

    // 系统配置刷新不能改变已有选择的身份；切换验证读取系统确认的激活项。
    // Refreshing system profiles must preserve selection identities; switching checks the active profile confirmed by Windows.
    auto& ime = cmm::TsfImeManager::Instance();
    const auto methods = ime.GetInputMethods();
    IME_EXPECT(!methods.empty());
    input.RefreshInputMethods(); pump();
    const auto refreshed = ime.GetInputMethods();
    IME_EXPECT(methods.size() == refreshed.size());
    for (std::size_t i = 0; i < methods.size(); ++i) {
        IME_EXPECT(!methods[i].name.empty() && methods[i].id == refreshed[i].id && methods[i].name == refreshed[i].name);
        for (std::size_t j = 0; j < i; ++j) IME_EXPECT(methods[i].id != methods[j].id);
    }
    const auto original = std::find_if(methods.begin(), methods.end(), [](const auto& method) { return method.active; });
    struct RestoreProfile {
        cmm::TsfImeManager& manager;
        std::uint32_t id;
        ~RestoreProfile() { if (id != UINT_MAX) manager.ActivateInputMethodOnWindowThread(id); }
    } restore{ime, original == methods.end() ? UINT_MAX : original->id};
    for (const auto& method : methods) {
        input.SelectInputMethod(method.id); pump();
        const auto selected = ime.GetInputMethods();
        IME_EXPECT(std::count_if(selected.begin(), selected.end(), [](const auto& item) { return item.active; }) == 1);
        IME_EXPECT(std::any_of(selected.begin(), selected.end(), [&](const auto& item) { return item.active && item.id == method.id; }));
        IME_EXPECT(input.VirtualImeEnabled() == method.ime);
    }
    if (restore.id != UINT_MAX) { input.SelectInputMethod(restore.id); pump(); }
    input.SetVirtualImeEnabled(false); pump();
    IME_EXPECT(input.QueueVirtualCharacter(L'a'));
    IME_EXPECT(input.QueueVirtualCharacter(L'b'));
    IME_EXPECT(input.QueueVirtualKey(VK_BACK));
    IME_EXPECT(input.QueueVirtualCharacter(L'中'));
    IME_EXPECT(input.QueueVirtualKey(VK_TAB));
    pump();
    auto events = input.ConsumeTextEditEvents();
    IME_EXPECT(events.keyEvents.size() == 5);
    IME_EXPECT(events.keyEvents[0].text == "a" && events.keyEvents[1].text == "b");
    IME_EXPECT(events.keyEvents[2].action == cmm::TextKeyAction::Backspace && events.keyEvents[3].text == "中");
    IME_EXPECT(events.keyEvents[4].action == cmm::TextKeyAction::Confirm);
    input.QueueVirtualCharacter(L'x');
    input.SetTextEditing(false); input.SetTextEditing(true); pump();
    IME_EXPECT(input.ConsumeTextEditEvents().keyEvents.empty());

    // 可选实机验证使用本机已安装输入法，不依赖测试词库；普通构建保留确定性协议测试。
    // Optional live verification uses the installed IME, with no test dictionary; regular builds keep deterministic protocol tests.
    if (GetEnvironmentVariableW(L"CMM_TEST_REAL_IME", nullptr, 0)) {
        const HWND previousWindow = GetForegroundWindow();
        ShowWindow(window, SW_SHOW);
        const DWORD previousThread = GetWindowThreadProcessId(previousWindow, nullptr);
        struct RestoreFocus {
            HWND test, previous;
            DWORD attached;
            ~RestoreFocus() {
                LockSetForegroundWindow(LSFW_UNLOCK);
                if (attached) AttachThreadInput(GetCurrentThreadId(), attached, FALSE);
                ShowWindow(test, SW_HIDE);
                if (previous) SetForegroundWindow(previous);
            }
        } focus{window, previousWindow, AttachThreadInput(GetCurrentThreadId(), previousThread, TRUE) ? previousThread : 0};
        SetForegroundWindow(window); SetFocus(nullptr); SetFocus(window);
        pump();
        IME_EXPECT(GetForegroundWindow() == window);
        LockSetForegroundWindow(LSFW_LOCK);
        input.SetVirtualImeEnabled(true); pump();
        IME_EXPECT(input.VirtualImeEnabled());
        const ULONGLONG ready = GetTickCount64() + 1000;
        while (GetTickCount64() < ready) { MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); pump(); }
        input.SetActiveDevice(cmm::InputDevice::Gamepad);
        for (wchar_t ch : std::wstring(L"nihao")) {
            IME_EXPECT(GetForegroundWindow() == window && GetFocus() == window);
            input.QueueVirtualCharacter(ch);
            const auto until = GetTickCount64() + 80;
            while (GetTickCount64() < until) { MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); pump(); }
        }
        const ULONGLONG deadline = GetTickCount64() + 1500;
        while (!cmm::TsfImeManager::Instance().GetSnapshot().visible && GetTickCount64() < deadline) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); pump();
        }
        events = input.ConsumeTextEditEvents();
        std::printf("[IME] preedit=%s candidates=%zu committed_events=%zu\n", events.imeComposition.c_str(), events.imeCandidates.candidates.size(), events.keyEvents.size());
        IME_EXPECT(events.imeActive && events.imeComposition == "ni'hao" && !events.imeCandidates.candidates.empty() && events.keyEvents.empty());
        IME_EXPECT(input.GetActiveDevice() == cmm::InputDevice::Gamepad);
        // 支持预读的实机输入法应允许越过原生短页继续浏览，且浏览本身不能提交文字。
        // A live IME supporting prefetch must browse beyond its short native page without committing text.
        if (events.imeCandidates.expanded && events.imeCandidates.candidates.size() > 20) {
            const auto expected = events.imeCandidates.candidates[20];
            const auto next = events.imeCandidates.pageStart + 20;
            input.BrowseImeCandidate(next, false); pump();
            events = input.ConsumeTextEditEvents();
            IME_EXPECT(events.imeActive && events.keyEvents.empty() && events.imeCandidates.pageStart == next);
            IME_EXPECT(events.imeCandidates.candidates.front() == expected);
            std::printf("[IME] continuation_start=%u candidates=%zu\n", next, events.imeCandidates.candidates.size());
        }
        const auto chosen = events.imeCandidates.candidates.front();
        input.SelectImeCandidate(events.imeCandidates.pageStart); pump();
        const auto commitDeadline = GetTickCount64() + 1000;
        while (GetTickCount64() < commitDeadline) { MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); pump(); }

        events = input.ConsumeTextEditEvents();
        IME_EXPECT(!events.imeActive && events.keyEvents.size() == 1 && events.keyEvents.back().text == chosen);
        auto key = [&](UINT vk, wchar_t character = 0) {
            if (GetForegroundWindow() != window || GetFocus() != window) return false;
            input.QueueVirtualKey(vk, character);
            const auto until = GetTickCount64() + 120;
            while (GetTickCount64() < until) { MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); pump(); }
            return true;
        };
        IME_EXPECT(key('N', L'n') && key('I', L'i'));
        events = input.ConsumeTextEditEvents();
        IME_EXPECT(events.imeActive && events.keyEvents.empty());
        IME_EXPECT(key(VK_BACK));
        events = input.ConsumeTextEditEvents();
        IME_EXPECT(events.imeActive && events.imeComposition == "n" && events.keyEvents.empty());
        IME_EXPECT(key(VK_ESCAPE));
        events = input.ConsumeTextEditEvents();
        IME_EXPECT(!events.imeActive && events.keyEvents.empty());
        IME_EXPECT(key('N', L'n') && key('I', L'i'));
        events = input.ConsumeTextEditEvents();
        IME_EXPECT(events.imeActive && !events.imeCandidates.candidates.empty());
        const auto spaceChoice = events.imeCandidates.candidates[events.imeCandidates.selectedInPage];
        IME_EXPECT(key(VK_SPACE, L' '));
        events = input.ConsumeTextEditEvents();
        IME_EXPECT(!events.imeActive && events.keyEvents.size() == 1 && events.keyEvents.front().text == spaceChoice);
        IME_EXPECT(input.GetActiveDevice() == cmm::InputDevice::Gamepad);
    }
    input.SetVirtualImeEnabled(false); pump();
    input.SetTextEditing(false); pump();
    input.DetachFromWindow(); DestroyWindow(window);
    CoUninitialize();
    std::printf("[PASS] TestVirtualInputQueue\n");
    return 0;
}
