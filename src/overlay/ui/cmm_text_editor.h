#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cmm::ui {

// 编辑核心独立于窗口与绘制；所有位置均为 UTF-8 字节偏移，变更统一进入撤销历史。
// The editor is independent of windows and rendering; positions are UTF-8 byte offsets and mutations share undo history.
class TextEditor {
public:
    std::string text;
    std::size_t caret = 0;
    std::size_t anchor = 0;

    void ResetHistory() { undo.clear(); redo.clear(); }
    bool HasSelection() const { return caret != anchor; }
    std::pair<std::size_t, std::size_t> Selection() const { return std::minmax(caret, anchor); }
    std::string SelectedText() const {
        const auto [lo, hi] = Selection();
        return text.substr(lo, hi - lo);
    }
    void MoveTo(std::size_t pos, bool extend = false) {
        caret = Snap(text, pos);
        if (!extend) anchor = caret;
    }
    void SelectAll() { anchor = 0; caret = text.size(); }

    // 按完整字符簇截断后再替换选区，无法容纳首字符时保留原文与选区。
    // Truncate at complete cluster boundaries before replacing the selection; preserve it if the first cluster cannot fit.
    bool Insert(std::string_view input, std::size_t maxBytes, bool multiline) {
        std::string normalized;
        for (std::size_t i = 0; i < input.size();) {
            const auto start = i;
            const auto cp = Decode(input, i);
            if (cp == '\r' || cp == '\n') {
                if (cp == '\r' && i < input.size() && input[i] == '\n') ++i;
                normalized.push_back(multiline ? '\n' : ' ');
            } else if (cp == '\t') {
                normalized.push_back(' ');
            } else if (cp >= 0x20 && cp != 0x7f && (cp != 0xfffd || input.substr(start, i - start) == "\xef\xbf\xbd")) {
                normalized.append(input.substr(start, i - start));
            }
        }
        if (normalized.empty()) return false;
        const auto [lo, hi] = Selection();
        const auto remaining = text.size() - (hi - lo);
        const auto room = maxBytes > remaining ? maxBytes - remaining : 0;
        std::size_t accepted = 0;
        while (accepted < normalized.size()) {
            const auto end = Next(normalized, accepted);
            if (end > room) break;
            accepted = end;
        }
        if (!accepted) return false;
        SaveUndo();
        text.replace(lo, hi - lo, normalized, 0, accepted);
        caret = anchor = lo + accepted;
        return true;
    }
    bool EraseSelection() {
        if (!HasSelection()) return false;
        SaveUndo();
        const auto [lo, hi] = Selection();
        text.erase(lo, hi - lo);
        caret = anchor = lo;
        return true;
    }
    void Erase(bool backwards, bool word = false) {
        if (HasSelection()) { EraseSelection(); return; }
        const auto end = word ? WordBoundary(backwards) : (backwards ? Previous(text, caret) : Next(text, caret));
        if (end == caret) return;
        SaveUndo();
        const auto lo = std::min(caret, end);
        text.erase(lo, std::max(caret, end) - lo);
        caret = anchor = lo;
    }
    void MoveHorizontal(bool backwards, bool extend, bool word) {
        if (!extend && HasSelection()) {
            const auto [lo, hi] = Selection();
            MoveTo(backwards ? lo : hi);
        } else {
            MoveTo(word ? WordBoundary(backwards) : (backwards ? Previous(text, caret) : Next(text, caret)), extend);
        }
    }
    std::pair<std::size_t, std::size_t> LineAt(std::size_t pos) const {
        pos = std::min(pos, text.size());
        auto start = pos == 0 ? std::string::npos : text.rfind('\n', pos - 1);
        auto end = text.find('\n', pos);
        return {start == std::string::npos ? 0 : start + 1, end == std::string::npos ? text.size() : end};
    }
    std::pair<std::size_t, std::size_t> WordAt(std::size_t pos) const {
        if (text.empty()) return {0, 0};
        pos = pos == text.size() ? Previous(text, pos) : Snap(text, pos);
        const auto kind = KindAt(pos);
        auto lo = pos, hi = Next(text, pos);
        while (lo > 0 && KindAt(Previous(text, lo)) == kind) lo = Previous(text, lo);
        while (hi < text.size() && KindAt(hi) == kind) hi = Next(text, hi);
        return {lo, hi};
    }
    void BeginSelection(std::size_t pos, unsigned clicks, bool extend) {
        dragUnit = clicks >= 3 ? 3 : clicks;
        if (dragUnit == 1) { MoveTo(pos, extend); dragStart = Selection(); return; }
        dragStart = dragUnit == 2 ? WordAt(pos) : LineAt(pos);
        if (dragUnit == 3 && dragStart.second < text.size()) ++dragStart.second;
        anchor = dragStart.first;
        caret = dragStart.second;
    }
    void DragSelection(std::size_t pos) {
        if (dragUnit <= 1) { MoveTo(pos, true); return; }
        auto range = dragUnit == 2 ? WordAt(pos) : LineAt(pos);
        if (dragUnit == 3 && range.second < text.size()) ++range.second;
        anchor = pos < dragStart.first ? dragStart.second : dragStart.first;
        caret = pos < dragStart.first ? range.first : range.second;
    }
    void Undo() { Restore(undo, redo); }
    void Redo() { Restore(redo, undo); }

    // 解码时拒绝过长编码、孤立代理与越界码点，供外部输入边界统一使用。
    // Reject overlong encodings, isolated surrogates and out-of-range scalars at the external input boundary.
    static std::uint32_t Decode(std::string_view s, std::size_t& p) {
        const auto lead = static_cast<unsigned char>(s[p++]);
        if (lead < 0x80) return lead;
        const int n = lead >= 0xc2 && lead <= 0xdf ? 1 : lead <= 0xef && lead >= 0xe0 ? 2 : lead >= 0xf0 && lead <= 0xf4 ? 3 : 0;
        if (!n || p + n > s.size()) return 0xfffd;
        std::uint32_t cp = lead & ((1u << (6 - n)) - 1);
        for (int k = 0; k < n; ++k) {
            const auto c = static_cast<unsigned char>(s[p]);
            if ((c & 0xc0) != 0x80) return 0xfffd;
            ++p;
            cp = (cp << 6) | (c & 0x3f);
        }
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return 0xfffd;
        return cp;
    }
    static std::size_t Next(std::string_view s, std::size_t pos) {
        if (pos >= s.size()) return s.size();
        auto p = pos;
        auto prev = Decode(s, p);
        unsigned regional = prev >= 0x1f1e6 && prev <= 0x1f1ff ? 1 : 0;
        while (p < s.size()) {
            auto end = p;
            const auto cp = Decode(s, end);
            const bool flag = regional == 1 && cp >= 0x1f1e6 && cp <= 0x1f1ff;
            if (!Extend(cp) && cp != 0x200d && prev != 0x200d && !flag && !(prev == '\r' && cp == '\n')) break;
            p = end;
            prev = cp;
            if (flag) ++regional;
        }
        return p;
    }
    static std::size_t Previous(std::string_view s, std::size_t pos) {
        std::size_t prior = 0;
        for (std::size_t p = 0; p < std::min(pos, s.size());) { prior = p; p = Next(s, p); }
        return prior;
    }
    static std::size_t Snap(std::string_view s, std::size_t pos) {
        if (pos >= s.size()) return s.size();
        std::size_t p = 0;
        while (p < pos) { const auto next = Next(s, p); if (next > pos) break; p = next; }
        return p;
    }

private:
    struct Snapshot { std::string text; std::size_t caret, anchor; };
    std::vector<Snapshot> undo, redo;
    unsigned dragUnit = 1;
    std::pair<std::size_t, std::size_t> dragStart{};
    void SaveUndo() {
        if (undo.size() == 128) undo.erase(undo.begin());
        undo.push_back({text, caret, anchor});
        redo.clear();
    }
    void Restore(std::vector<Snapshot>& from, std::vector<Snapshot>& to) {
        if (from.empty()) return;
        to.push_back({text, caret, anchor});
        auto state = std::move(from.back());
        from.pop_back();
        text = std::move(state.text); caret = state.caret; anchor = state.anchor;
    }
    static bool Extend(std::uint32_t cp) {
        if ((cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0xe0100 && cp <= 0xe01ef) ||
            (cp >= 0x1f3fb && cp <= 0x1f3ff) || (cp >= 0xe0020 && cp <= 0xe007f)) return true;
        if (cp > 0xffff) return false;
        const wchar_t ch = static_cast<wchar_t>(cp);
        WORD type = 0;
        GetStringTypeW(CT_CTYPE3, &ch, 1, &type);
        return (type & (C3_NONSPACING | C3_DIACRITIC | C3_VOWELMARK)) != 0;
    }
    int KindAt(std::size_t pos) const {
        auto p = pos;
        const auto cp = Decode(text, p);
        if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n') return 0;
        if (cp > 0xffff) return 2;
        const wchar_t ch = static_cast<wchar_t>(cp);
        WORD type = 0;
        GetStringTypeW(CT_CTYPE1, &ch, 1, &type);
        return cp == '_' || (type & (C1_ALPHA | C1_DIGIT)) ? 1 : 2;
    }
    std::size_t WordBoundary(bool backwards) const {
        auto p = caret;
        if (backwards) {
            while (p > 0 && KindAt(Previous(text, p)) == 0) p = Previous(text, p);
            if (p > 0) p = WordAt(Previous(text, p)).first;
        } else {
            if (p < text.size()) p = WordAt(p).second;
            while (p < text.size() && KindAt(p) == 0) p = Next(text, p);
        }
        return p;
    }
};

// 文本编辑模块命名空间结束。
// End of the text editor namespace.
}
