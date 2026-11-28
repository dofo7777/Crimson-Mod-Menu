#pragma once

#include <windows.h>
#include <olectl.h>
#include <msctf.h>
#include <textstor.h>
#include <tsattrs.h>
#include <inputscope.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace cmm {

// 组合文本由 TSF 持有，确认后才交给统一编辑器；所有方法只在窗口线程调用。
// TSF owns preedit text and delivers it to the shared editor on commit; all methods run on the window thread.
class ImeTextStore final : public ITextStoreACP, public ITfContextOwnerCompositionSink {
public:
    using Update = std::function<void(const std::wstring&, LONG, const std::wstring&, bool)>;
    explicit ImeTextStore(HWND window, Update update) : window_(window), update_(std::move(update)) {}
    void Discard() {
        text_.clear(); composing_ = false; dirty_ = false;
        selection_ = {0, 0, {TS_AE_END, FALSE}};
        update_({}, 0, {}, false);
        update_ = [](const auto&, LONG, const auto&, bool) {};
    }
    void SetCaret(RECT caret) {
        caret_ = caret;
        if (sink_ && (sinkMask_ & TS_AS_LAYOUT_CHANGE)) sink_->OnLayoutChange(TS_LC_CHANGE, 0);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(ITextStoreACP)) *out = static_cast<ITextStoreACP*>(this);
        else if (iid == __uuidof(ITfContextOwnerCompositionSink)) *out = static_cast<ITfContextOwnerCompositionSink*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = --refs_;
        if (!refs) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID iid, IUnknown* unknown, DWORD mask) override {
        if (iid != __uuidof(ITextStoreACPSink)) return E_INVALIDARG;
        ITextStoreACPSink* next = nullptr;
        if (!unknown || FAILED(unknown->QueryInterface(iid, reinterpret_cast<void**>(&next)))) return E_NOINTERFACE;
        if (sink_) {
            IUnknown* currentIdentity = nullptr;
            IUnknown* nextIdentity = nullptr;
            sink_->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&currentIdentity));
            next->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&nextIdentity));
            const bool same = currentIdentity == nextIdentity;
            currentIdentity->Release(); nextIdentity->Release();
            if (!same) { next->Release(); return CONNECT_E_ADVISELIMIT; }
            sink_->Release();
        }
        sink_ = next; sinkMask_ = mask;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(IUnknown* unknown) override {
        if (!sink_ || !unknown) return CONNECT_E_NOCONNECTION;
        IUnknown* identity = nullptr;
        IUnknown* current = nullptr;
        unknown->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&identity));
        sink_->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&current));
        const bool same = identity == current;
        identity->Release(); current->Release();
        if (!same) return CONNECT_E_NOCONNECTION;
        sink_->Release(); sink_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RequestLock(DWORD flags, HRESULT* session) override {
        if (!session) return E_POINTER;
        if (!sink_) return E_UNEXPECTED;
        if (lock_) {
            if (flags & TS_LF_SYNC) *session = TS_E_SYNCHRONOUS;
            else { pendingLock_ |= flags; *session = TS_S_ASYNC; }
            return S_OK;
        }
        // TSF 可能在只读锁内请求升级；释放当前锁后再串行授予，绝不重入编辑器。
        // TSF may request an upgrade under a read lock; grant it after release without reentering the editor.
        lock_ = flags;
        *session = sink_->OnLockGranted(flags);
        lock_ = 0;
        while (pendingLock_) {
            const DWORD pending = pendingLock_; pendingLock_ = 0;
            lock_ = pending; sink_->OnLockGranted(pending); lock_ = 0;
        }
        Publish();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(TS_STATUS* status) override {
        if (!status) return E_POINTER;
        *status = {0, TS_SS_NOHIDDENTEXT}; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInsert(LONG start, LONG end, ULONG, LONG* resultStart, LONG* resultEnd) override {
        if (!resultStart || !resultEnd) return E_POINTER;
        if (!Range(start, end)) return TS_E_INVALIDPOS;
        *resultStart = start; *resultEnd = end; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSelection(ULONG index, ULONG count, TS_SELECTION_ACP* selection, ULONG* fetched) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if (!fetched || (count && !selection)) return E_POINTER;
        *fetched = 0;
        if (index != TS_DEFAULT_SELECTION && index != 0) return E_INVALIDARG;
        if (count) { *selection = selection_; *fetched = 1; }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(ULONG count, const TS_SELECTION_ACP* selection) override {
        if (!Writable()) return TS_E_NOLOCK;
        if (count != 1 || !selection) return E_INVALIDARG;
        if (!Range(selection->acpStart, selection->acpEnd)) return TS_E_INVALIDPOS;
        selection_ = *selection; dirty_ = true; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetText(LONG start, LONG end, WCHAR* plain, ULONG capacity, ULONG* copied,
                                      TS_RUNINFO* runs, ULONG runCapacity, ULONG* runCount, LONG* next) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if ((capacity && (!plain || !copied)) || (runCapacity && (!runs || !runCount))) return E_POINTER;
        if (end == -1) end = static_cast<LONG>(text_.size());
        if (!Range(start, end)) return TS_E_INVALIDPOS;
        const ULONG length = static_cast<ULONG>(end - start);
        const ULONG taken = capacity ? std::min(length, capacity) : (runCapacity ? length : 0);
        if (capacity) std::copy_n(text_.data() + start, taken, plain);
        if (copied) *copied = capacity ? taken : 0;
        if (runCount) *runCount = runCapacity && taken ? 1 : 0;
        if (runCapacity && taken) *runs = {taken, TS_RT_PLAIN};
        if (next) *next = start + taken;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetText(DWORD, LONG start, LONG end, const WCHAR* text, ULONG count, TS_TEXTCHANGE* change) override {
        if (!Writable()) return TS_E_NOLOCK;
        if (!change || (count && !text)) return E_POINTER;
        if (!Range(start, end)) return TS_E_INVALIDPOS;
        text_.replace(start, end - start, text ? text : L"", count);
        *change = {start, end, start + static_cast<LONG>(count)};
        selection_.acpStart = selection_.acpEnd = change->acpNewEnd;
        dirty_ = true; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFormattedText(LONG, LONG, IDataObject**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEmbedded(LONG, REFGUID, REFIID, IUnknown**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInsertEmbedded(const GUID*, const FORMATETC*, BOOL* insertable) override {
        if (!insertable) return E_POINTER;
        *insertable = FALSE; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbedded(DWORD, LONG, LONG, IDataObject*, TS_TEXTCHANGE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertTextAtSelection(DWORD flags, const WCHAR* text, ULONG count, LONG* start, LONG* end, TS_TEXTCHANGE* change) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if (start) *start = selection_.acpStart;
        if (end) *end = selection_.acpStart + static_cast<LONG>(count);
        if (flags & TS_IAS_QUERYONLY) return S_OK;
        const LONG insertion = selection_.acpStart;
        const HRESULT hr = SetText(0, selection_.acpStart, selection_.acpEnd, text, count, change);
        if (SUCCEEDED(hr) && end) *end = insertion + static_cast<LONG>(count);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbeddedAtSelection(DWORD, IDataObject*, LONG*, LONG*, TS_TEXTCHANGE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RequestSupportedAttrs(DWORD, ULONG count, const TS_ATTRID* ids) override { return RequestAttributes(count, ids); }
    HRESULT STDMETHODCALLTYPE RequestAttrsAtPosition(LONG, ULONG count, const TS_ATTRID* ids, DWORD) override { return RequestAttributes(count, ids); }
    HRESULT STDMETHODCALLTYPE RequestAttrsTransitioningAtPosition(LONG, ULONG, const TS_ATTRID*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FindNextAttrTransition(LONG, LONG halt, ULONG, const TS_ATTRID*, DWORD, LONG* next, BOOL* found, LONG* offset) override {
        if (!next || !found || !offset) return E_POINTER;
        *next = halt; *found = FALSE; *offset = 0; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RetrieveRequestedAttrs(ULONG capacity, TS_ATTRVAL* values, ULONG* count) override {
        if (!count || (capacity && !values)) return E_POINTER;
        *count = std::min(capacity, static_cast<ULONG>(attributes_.size()));
        std::copy_n(attributes_.begin(), *count, values);
        attributes_.erase(attributes_.begin(), attributes_.begin() + *count);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEndACP(LONG* end) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if (!end) return E_POINTER;
        *end = static_cast<LONG>(text_.size()); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetActiveView(TsViewCookie* view) override {
        if (!view) return E_POINTER;
        *view = 0; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetACPFromPoint(TsViewCookie view, const POINT*, DWORD, LONG* position) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if (view || !position) return E_INVALIDARG;
        *position = selection_.acpEnd; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextExt(TsViewCookie view, LONG start, LONG end, RECT* rect, BOOL* clipped) override {
        if (!(lock_ & TS_LF_READ)) return TS_E_NOLOCK;
        if (view || !rect || !clipped) return E_INVALIDARG;
        if (!Range(start, end)) return TS_E_INVALIDPOS;
        *rect = caret_; MapWindowPoints(window_, nullptr, reinterpret_cast<POINT*>(rect), 2);
        *clipped = FALSE; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetScreenExt(TsViewCookie view, RECT* rect) override {
        if (view || !rect) return E_INVALIDARG;
        GetClientRect(window_, rect); MapWindowPoints(window_, nullptr, reinterpret_cast<POINT*>(rect), 2);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetWnd(TsViewCookie view, HWND* window) override {
        if (view || !window) return E_INVALIDARG;
        *window = window_; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnStartComposition(ITfCompositionView*, BOOL* accept) override {
        if (!accept) return E_POINTER;
        *accept = TRUE; composing_ = true; dirty_ = true; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnUpdateComposition(ITfCompositionView*, ITfRange*) override { dirty_ = true; return S_OK; }
    HRESULT STDMETHODCALLTYPE OnEndComposition(ITfCompositionView*) override {
        composing_ = false; dirty_ = true;
        if (!lock_) Publish();
        return S_OK;
    }

private:
    // 明确告知系统这是可编辑的普通横排文本，输入范围沿用默认值。
    // Tell the system that this is editable horizontal text with the default input scope.
    HRESULT RequestAttributes(ULONG count, const TS_ATTRID* ids) {
        if (count && !ids) return E_POINTER;
        attributes_.clear();
        for (const auto& id : {TSATTRID_Text_ReadOnly, TSATTRID_Text_VerticalWriting, TSATTRID_Text_Orientation, GUID_PROP_INPUTSCOPE}) {
            if (count && std::find(ids, ids + count, id) == ids + count) continue;
            TS_ATTRVAL value{};
            value.idAttr = id;
            value.varValue.vt = id == GUID_PROP_INPUTSCOPE ? VT_UNKNOWN : id == TSATTRID_Text_Orientation ? VT_I4 : VT_BOOL;
            attributes_.push_back(value);
        }
        return S_OK;
    }
    ~ImeTextStore() { if (sink_) sink_->Release(); }
    bool Range(LONG start, LONG end) const { return start >= 0 && end >= start && end <= static_cast<LONG>(text_.size()); }
    bool Writable() const { return (lock_ & TS_LF_READWRITE) == TS_LF_READWRITE; }
    void Publish() {
        if (!dirty_ || publishing_) return;
        publishing_ = true; dirty_ = false;
        if (composing_) update_(text_, selection_.acpEnd, {}, true);
        else {
            const std::wstring committed = std::move(text_);
            text_.clear(); selection_ = {0, 0, {TS_AE_END, FALSE}};
            update_({}, 0, committed, false);
            if (!committed.empty() && sink_) {
                // 已确认文本归编辑器管理；通知 TSF 文档归零以便继续下一次组合。
                // The editor now owns committed text; notify TSF that the document is empty for the next composition.
                TS_TEXTCHANGE change{0, static_cast<LONG>(committed.size()), 0};
                if (sinkMask_ & TS_AS_TEXT_CHANGE) sink_->OnTextChange(0, &change);
                if (sinkMask_ & TS_AS_SEL_CHANGE) sink_->OnSelectionChange();
            }
        }
        publishing_ = false;
    }
    ULONG refs_ = 1;
    HWND window_;
    Update update_;
    ITextStoreACPSink* sink_ = nullptr;
    DWORD sinkMask_ = 0, lock_ = 0, pendingLock_ = 0;
    bool composing_ = false, dirty_ = false, publishing_ = false;
    std::wstring text_;
    std::vector<TS_ATTRVAL> attributes_;
    TS_SELECTION_ACP selection_{0, 0, {TS_AE_END, FALSE}};
    RECT caret_{0, 0, 1, 20};
};

// 命名空间结束。
// End namespace.
}
