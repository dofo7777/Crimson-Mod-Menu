#include "cmm_ui_controller.h"
#include "cmm_ui_widgets.h"
#include "../cmm_font_loader.h"
#include "../cmm_key_icons.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"

#include <algorithm>
#include <cmath>

namespace cmm::ui {

bool UiController::Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule) {
    m_dwriteFactory = dwriteFactory;
    m_selfModule = selfModule;
    FontLoader::Instance().Initialize(selfModule, dwriteFactory);
    OverlayAssets::Instance().LoadResources(dc, selfModule);
    return true;
}

void UiController::Release() {
    m_theme.Release();
    OverlayAssets::Instance().ReleaseResources();
    m_dwriteFactory = nullptr;
}

void UiController::NotifyOpened() {
    m_model.openAnimStartTick = GetTickCount64();
    m_model.isDraggingSlider = false;
    m_model.draggedRowIndex = SIZE_MAX;
    m_model.isDraggingScrollbar = false;
}

void UiController::ReturnToModList() {
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    if (m_model.inDetail) {
        AutoSaveActiveMod();
        m_model.inDetail = false;
        m_model.selectedRowIndex = m_model.savedListIndex;
        m_model.scrollOffset = 0.0f;
        m_model.targetScrollOffset = 0.0f;
    }
}

void UiController::AutoSaveActiveMod() {
    if (!m_model.inDetail) return;
    if (!HostConfigStore::Instance().GetSnapshot().auto_save) return;
    ModRegistry::Instance().SaveMod(m_model.activeModIndex);
    HostConfigStore::Instance().RequestAsyncSave();
}

void UiController::SaveAllModsSilent() {
    const auto mods = ModRegistry::Instance().GetModsSnapshot();
    for (std::size_t i = 0; i < mods.size(); ++i) {
        ModRegistry::Instance().SaveMod(i);
    }
    HostConfigStore::Instance().RequestAsyncSave();
}

void UiController::CommitTextEdit() {
    if (!m_model.isEditingText) return;
    if (m_model.editingRowIndex < m_model.rows.size()) {
        const auto& row = m_model.rows[m_model.editingRowIndex];
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        if (m_model.editingIsHexColor) {
            CrimsonColorRGBA col{};
            if (ParseHexColor(m_model.editingBuffer, col)) {
                OwnedSettingValue val;
                val.type = CRIMSON_VALUE_COLOR;
                val.color_val = col;
                ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            }
        } else if (m_model.editingNumeric) {
            try {
                float v = std::stof(m_model.editingBuffer);
                v = std::clamp(v, row.item.min_value, row.item.max_value);
                OwnedSettingValue val;
                if (row.item.is_integer || row.item.current_value.type == CRIMSON_VALUE_INT) {
                    val.type = CRIMSON_VALUE_INT;
                    val.int_val = static_cast<std::int32_t>(std::lround(v));
                } else {
                    val.type = CRIMSON_VALUE_FLOAT;
                    val.float_val = v;
                }
                ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            } catch (...) {
            }
        } else {
            ModRegistry::Instance().SetItemTextValue(
                row.mod_index, row.tab_index, row.sec_index, row.item_index, m_model.editingBuffer);
        }
        AutoSaveActiveMod();
    }
    CancelTextEdit();
}

void UiController::CancelTextEdit() {
    m_model.isEditingText = false;
    m_model.editingMultiline = false;
    m_model.editingNumeric = false;
    m_model.editingIsHexColor = false;
    m_model.editingRowIndex = SIZE_MAX;
    m_model.editingBuffer.clear();
    m_model.editingCaret = 0;
    m_model.editingSelAnchor = 0;
    m_model.imeComposition.clear();
    m_model.imeCursorPos = -1;
    m_model.imeActive = false;
    OverlayInput::Instance().SetTextEditing(false, false);
}

void UiController::DeleteSelectedText() {
    const std::size_t a = std::min(m_model.editingSelAnchor, m_model.editingBuffer.size());
    const std::size_t b = std::min(m_model.editingCaret, m_model.editingBuffer.size());
    if (a == b) return;
    const std::size_t lo = std::min(a, b);
    const std::size_t hi = std::max(a, b);
    m_model.editingBuffer.erase(lo, hi - lo);
    m_model.editingCaret = lo;
    m_model.editingSelAnchor = lo;
}

void UiController::InsertTextAtCaret(const std::string& utf8, std::size_t maxLen) {
    if (utf8.empty()) return;
    DeleteSelectedText();
    if (m_model.editingBuffer.size() + utf8.size() > maxLen) return;
    m_model.editingCaret = std::min(m_model.editingCaret, m_model.editingBuffer.size());
    m_model.editingBuffer.insert(m_model.editingCaret, utf8);
    m_model.editingCaret += utf8.size();
    m_model.editingSelAnchor = m_model.editingCaret;
}

void UiController::MoveCaretVertical(int lineDelta, bool extendSelection) {
    const auto& buf = m_model.editingBuffer;
    const std::size_t pos = std::min(m_model.editingCaret, buf.size());

    std::size_t curLineStart = buf.rfind('\n', pos == 0 ? 0 : pos - 1);
    if (pos == 0 || curLineStart == std::string::npos) curLineStart = 0;
    else ++curLineStart;
    const std::size_t colBytes = pos - curLineStart;

    if (lineDelta < 0) {
        if (curLineStart == 0) {
            m_model.editingCaret = 0;
        } else {
            const std::size_t prevLineEnd = curLineStart - 1;
            std::size_t prevLineStart = (prevLineEnd == 0) ? std::string::npos : buf.rfind('\n', prevLineEnd - 1);
            prevLineStart = (prevLineStart == std::string::npos) ? 0 : (prevLineStart + 1);
            m_model.editingCaret = std::min(prevLineStart + colBytes, prevLineEnd);
            while (m_model.editingCaret > prevLineStart &&
                   (static_cast<unsigned char>(buf[m_model.editingCaret]) & 0xC0u) == 0x80u) {
                --m_model.editingCaret;
            }
        }
    } else if (lineDelta > 0) {
        const std::size_t curLineEnd = buf.find('\n', pos);
        if (curLineEnd == std::string::npos) {
            m_model.editingCaret = buf.size();
        } else {
            const std::size_t nextLineStart = curLineEnd + 1;
            std::size_t nextLineEnd = buf.find('\n', nextLineStart);
            if (nextLineEnd == std::string::npos) nextLineEnd = buf.size();
            m_model.editingCaret = std::min(nextLineStart + colBytes, nextLineEnd);
            while (m_model.editingCaret > nextLineStart && m_model.editingCaret < buf.size() &&
                   (static_cast<unsigned char>(buf[m_model.editingCaret]) & 0xC0u) == 0x80u) {
                --m_model.editingCaret;
            }
        }
    }
    if (!extendSelection) m_model.editingSelAnchor = m_model.editingCaret;
}

void UiController::ProcessTextEditInput(const MouseState& mouse) {
    if (mouse.leftClicked || mouse.rightClicked) {
        if (m_model.editingRowIndex >= m_model.rows.size() ||
            !PointInRect(mouse.x, mouse.y, m_model.rows[m_model.editingRowIndex].controlBounds)) {
            CommitTextEdit();
            return;
        }
        // 点击输入框内部时，把光标移动到末尾（便于继续输入）
        m_model.editingCaret = m_model.editingBuffer.size();
        m_model.editingSelAnchor = m_model.editingCaret;
    }

    const auto ev = OverlayInput::Instance().ConsumeTextEditEvents();
    const std::size_t maxLen = (m_model.editingRowIndex < m_model.rows.size() &&
                                m_model.rows[m_model.editingRowIndex].item.max_length > 0)
                                   ? m_model.rows[m_model.editingRowIndex].item.max_length
                                   : (m_model.editingMultiline ? 1024u : 128u);

    for (const auto& ke : ev.keyEvents) {
        switch (ke.action) {
            case TextKeyAction::Backspace:
                if (m_model.editingCaret != m_model.editingSelAnchor) {
                    DeleteSelectedText();
                } else if (m_model.editingCaret > 0) {
                    const std::size_t prev = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingBuffer.erase(prev, m_model.editingCaret - prev);
                    m_model.editingCaret = prev;
                    m_model.editingSelAnchor = prev;
                }
                break;

            case TextKeyAction::Delete:
                if (m_model.editingCaret != m_model.editingSelAnchor) {
                    DeleteSelectedText();
                } else if (m_model.editingCaret < m_model.editingBuffer.size()) {
                    const std::size_t next = NextUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingBuffer.erase(m_model.editingCaret, next - m_model.editingCaret);
                }
                break;

            case TextKeyAction::MoveLeft:
                m_model.editingCaret = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::MoveRight:
                m_model.editingCaret = NextUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::MoveUp:
                if (m_model.editingMultiline) MoveCaretVertical(-1, ke.shiftHeld);
                break;

            case TextKeyAction::MoveDown:
                if (m_model.editingMultiline) MoveCaretVertical(1, ke.shiftHeld);
                break;

            case TextKeyAction::Home:
                m_model.editingCaret = 0;
                if (!ke.shiftHeld) m_model.editingSelAnchor = 0;
                break;

            case TextKeyAction::End:
                m_model.editingCaret = m_model.editingBuffer.size();
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::InsertNewline:
                if (!m_model.editingIsHexColor) {
                    m_model.editingMultiline = true;
                    InsertTextAtCaret("\n", std::max<std::size_t>(maxLen, 512u));
                }
                break;

            case TextKeyAction::SelectAll:
                m_model.editingSelAnchor = 0;
                m_model.editingCaret = m_model.editingBuffer.size();
                break;

            case TextKeyAction::Copy:
            case TextKeyAction::Cut: {
                if (m_model.editingSelAnchor != m_model.editingCaret) {
                    const std::size_t lo = std::min(m_model.editingSelAnchor, m_model.editingCaret);
                    const std::size_t hi = std::max(m_model.editingSelAnchor, m_model.editingCaret);
                    OverlayInput::WriteClipboardUtf8(
                        OverlayInput::Instance().GetAttachedWindow(),
                        m_model.editingBuffer.substr(lo, hi - lo));
                    if (ke.action == TextKeyAction::Cut) DeleteSelectedText();
                }
                break;
            }

            case TextKeyAction::Paste: {
                std::string clip = OverlayInput::ReadClipboardUtf8(OverlayInput::Instance().GetAttachedWindow());
                // 统一 CRLF -> LF；单行模式把换行替换为空格
                std::string cleaned;
                cleaned.reserve(clip.size());
                for (char c : clip) {
                    if (c == '\r') continue;
                    if (c == '\n' && m_model.editingIsHexColor) continue;
                    if (c == '\n' && !m_model.editingMultiline) {
                        m_model.editingMultiline = true;
                    }
                    cleaned.push_back(c);
                }
                InsertTextAtCaret(cleaned, maxLen);
                break;
            }

            case TextKeyAction::Confirm:
                CommitTextEdit();
                return;

            case TextKeyAction::Cancel:
                CancelTextEdit();
                return;
        }
    }

    if (!ev.appendedUtf8.empty()) {
        InsertTextAtCaret(ev.appendedUtf8, maxLen);
    }
    if (!ev.imeCommitted.empty()) {
        InsertTextAtCaret(ev.imeCommitted, maxLen);
    }
    m_model.imeComposition = ev.imeComposition;
    m_model.imeCursorPos = ev.imeCursorPos;
    m_model.imeActive = ev.imeActive;

    if (ev.confirm) CommitTextEdit();
    else if (ev.cancel) CancelTextEdit();
}

void UiController::ResetCurrentPageDefaults(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail) return;
    if (ModRegistry::Instance().ResetToDefaults(m_model.activeModIndex, static_cast<int>(m_model.activeTabIndex))) {
        AutoSaveActiveMod();
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_reset", "Default settings restored."));
    }
}

void UiController::SaveCurrentMod(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail) return;
    ModRegistry::Instance().SaveMod(m_model.activeModIndex);
    HostConfigStore::Instance().RequestAsyncSave();
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_saved", "Settings saved."));
}

void UiController::AdjustRowValue(DisplayRow& row, int direction) {
    if (row.item.read_only) return;
    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        std::uint8_t* chPtr = nullptr;
        switch (row.sub_index) {
            case 0: chPtr = &val.color_val.r; break;
            case 1: chPtr = &val.color_val.g; break;
            case 2: chPtr = &val.color_val.b; break;
            default: chPtr = &val.color_val.a; break;
        }
        *chPtr = static_cast<std::uint8_t>(std::clamp(static_cast<int>(*chPtr) + direction * 5, 0, 255));
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Date) {
        int y = 2026, m = 1, d = 1;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d-%d-%d", &y, &m, &d);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) y = std::clamp(y + direction, 1900, 2100);
        else if (seg == 1) m = ((m - 1 + direction + 12) % 12) + 1;
        const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
        const int mdays[] = { 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        const int maxD = mdays[std::clamp(m, 1, 12) - 1];
        if (seg == 2) d = ((d - 1 + direction + maxD) % maxD) + 1;
        d = std::clamp(d, 1, maxD);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Time) {
        int hh = 12, mm = 0, ss = 0;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d:%d:%d", &hh, &mm, &ss);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) hh = (hh + direction + 24) % 24;
        else if (seg == 1) mm = (mm + direction + 60) % 60;
        else ss = (ss + direction + 60) % 60;
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh, mm, ss);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
        row.kind == RowKind::Dropdown) {
        ModRegistry::Instance().InteractWithItem(
            row.mod_index, row.tab_index, row.sec_index, row.item_index, direction);
        AutoSaveActiveMod();
    }
}

void UiController::SetSliderFromMouseX(DisplayRow& row, float virtualMouseX) {
    if (row.item.read_only) return;
    const float trackW = row.sliderTrackBounds.right - row.sliderTrackBounds.left;
    if (trackW <= 1.0f) return;
    const float ratio = std::clamp((virtualMouseX - row.sliderTrackBounds.left) / trackW, 0.0f, 1.0f);
    const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();

    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        const auto v = static_cast<std::uint8_t>(std::lround(ratio * 255.0f));
        if (row.sub_index == 0) val.color_val.r = v;
        else if (row.sub_index == 1) val.color_val.g = v;
        else if (row.sub_index == 2) val.color_val.b = v;
        else val.color_val.a = v;
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Slider) {
        const float range = row.item.max_value - row.item.min_value;
        float v = row.item.min_value + ratio * range;
        if (row.item.step > 0.0001f) {
            v = row.item.min_value + std::round((v - row.item.min_value) / row.item.step) * row.item.step;
        }
        v = std::clamp(v, row.item.min_value, row.item.max_value);
        auto newVal = row.item.current_value;
        if (row.item.is_integer || newVal.type == CRIMSON_VALUE_INT) {
            newVal.type = CRIMSON_VALUE_INT;
            newVal.int_val = static_cast<std::int32_t>(std::lround(v));
        } else {
            newVal.type = CRIMSON_VALUE_FLOAT;
            newVal.float_val = v;
        }
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, newVal);
        AutoSaveActiveMod();
    }
}

void UiController::ActivateRow(DisplayRow& row) {
    if (row.kind == RowKind::ModHeader) {
        m_model.savedListIndex = m_model.selectedRowIndex;
        m_model.activeModId = row.mod_id;
        m_model.activeModIndex = row.mod_index;
        m_model.activeTabIndex = 0;
        m_model.selectedRowIndex = 0;
        m_model.scrollOffset = 0.0f;
        m_model.targetScrollOffset = 0.0f;
        m_model.inDetail = true;
        return;
    }
    if (row.item.read_only) return;

    switch (row.kind) {
        case RowKind::Toggle:
        case RowKind::Button:
        case RowKind::Dropdown:
            ModRegistry::Instance().InteractWithItem(row.mod_index, row.tab_index, row.sec_index, row.item_index, 0);
            AutoSaveActiveMod();
            break;

        case RowKind::Keybind:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::KeyboardOnly);
            break;

        case RowKind::GamepadBind:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::GamepadOnly);
            break;

        case RowKind::ColorHeader: {
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            const std::string key = row.mod_id + ":" + row.item.key;
            if (m_model.expandedColors.contains(key)) m_model.expandedColors.erase(key);
            else m_model.expandedColors.insert(key);
            break;
        }

        case RowKind::Number:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = true;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = FormatItemValueText(row.item);
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            OverlayInput::Instance().SetTextEditing(true, false);
            break;

        case RowKind::Date:
        case RowKind::Time:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = FormatItemValueText(row.item);
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            OverlayInput::Instance().SetTextEditing(true, false);
            break;

        case RowKind::Text:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.isEditingText = true;
            m_model.editingMultiline = row.is_multiline_text;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = row.item.current_value.str_val;
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            OverlayInput::Instance().SetTextEditing(true, m_model.editingMultiline);
            break;

        case RowKind::ColorHex:
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = true;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = FormatItemValueText(row.item);
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            OverlayInput::Instance().SetTextEditing(true, false);
            break;

        default:
            break;
    }
}

void UiController::ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode) {
    m_model.visibleListHeight = vp.ListHeight();
    m_model.prevTabGuideBounds = {0, 0, 0, 0};
    m_model.nextTabGuideBounds = {0, 0, 0, 0};

    const bool showTabNavGuides = (dev == InputDevice::Gamepad) && m_model.inDetail && m_model.tabs.size() > 1u;
    float tabX = Layout::kTabbarLeft;
    if (showTabNavGuides) {
        const float guideY = Layout::kTabbarTop + (Layout::kTabbarHeight - Layout::kTabKeyguideSize) * 0.5f;
        m_model.prevTabGuideBounds = D2D1::RectF(Layout::kTabbarLeft, guideY,
                                                 Layout::kTabbarLeft + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
        tabX = Layout::kTabbarLeft + Layout::kTabKeyguideSize + 35.0f; // tabbar.css:47 #TabbarItemListWrap left:15px + margin-left:20px
    }

    for (auto& tab : m_model.tabs) {
        const std::wstring wt = Utf8ToWide(tab.display_title);
        const float measured = m_theme.MeasureTextWidth(wt, m_theme.FormatTab(), Layout::kTabMaxWidth);
        const float tw = std::clamp(measured + 44.0f, Layout::kTabMinWidth, Layout::kTabMaxWidth);
        if (tabX + tw > vp.viewW - 180.0f) {
            tab.bounds = {0, 0, 0, 0};
            continue;
        }
        tab.bounds = D2D1::RectF(tabX, Layout::kTabbarTop, tabX + tw, Layout::kTabbarTop + Layout::kTabbarHeight);
        tabX += tw + 6.0f;
    }

    if (showTabNavGuides) {
        const float guideY = Layout::kTabbarTop + (Layout::kTabbarHeight - Layout::kTabKeyguideSize) * 0.5f;
        m_model.nextTabGuideBounds = D2D1::RectF(tabX + 8.0f, guideY,
                                                 tabX + 8.0f + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
    }

    m_model.totalContentHeight = 0.0f;
    for (const auto& row : m_model.rows) {
        m_model.totalContentHeight += row.row_height + Layout::kRowGap;
    }
    const float listTop = vp.ListTop();
    const float listBottom = vp.ListBottom();
    const float listHeight = vp.ListHeight();
    const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
    m_model.targetScrollOffset = std::clamp(m_model.targetScrollOffset, 0.0f, maxScroll);
    m_model.scrollOffset += (m_model.targetScrollOffset - m_model.scrollOffset) * 0.35f;
    if (std::fabs(m_model.targetScrollOffset - m_model.scrollOffset) < 0.5f) {
        m_model.scrollOffset = m_model.targetScrollOffset;
    }

    float y = std::floor(listTop - m_model.scrollOffset);
    for (auto& row : m_model.rows) {
        const float h = row.row_height;
        const D2D1_RECT_F full = D2D1::RectF(Layout::kListLeft, y, Layout::kListLeft + Layout::kListWidth, y + h);
        y += h + Layout::kRowGap;

        if (full.bottom < listTop || full.top > listBottom) {
            row.bounds = {0, 0, 0, 0};
            row.controlBounds = {0, 0, 0, 0};
            row.leftArrowBounds = {0, 0, 0, 0};
            row.rightArrowBounds = {0, 0, 0, 0};
            row.sliderTrackBounds = {0, 0, 0, 0};
            row.inlineBtnBounds = {0, 0, 0, 0};
            continue;
        }

        row.bounds = full;
        const float ctrlLeft = full.right - Layout::kControlColW;
        const float ctrlRight = full.right;
        row.controlBounds = D2D1::RectF(ctrlLeft, full.top, ctrlRight, full.bottom);

        const float arrowTop = std::floor(full.top + (h - Layout::kArrowH) * 0.5f);
        row.leftArrowBounds = D2D1::RectF(ctrlLeft + Layout::kArrowMargin, arrowTop,
                                          ctrlLeft + Layout::kArrowMargin + Layout::kArrowW, arrowTop + Layout::kArrowH);
        row.rightArrowBounds = D2D1::RectF(ctrlRight - Layout::kArrowMargin - Layout::kArrowW, arrowTop,
                                           ctrlRight - Layout::kArrowMargin, arrowTop + Layout::kArrowH);
        if (row.kind == RowKind::Button) {
            row.inlineBtnBounds = D2D1::RectF(ctrlRight - 200.0f, full.top + 9.0f,
                                              ctrlRight - 20.0f, full.bottom - 9.0f);
        } else {
            row.inlineBtnBounds = {0, 0, 0, 0};
        }

        if (row.kind == RowKind::Slider || row.kind == RowKind::ColorChannel) {
            constexpr float kTrackHitH = 22.0f;
            // 对齐 selection.css #ReflectSliderSlideContainer：150px gauge + 10px + 数值在 400px 控件列居中
            const float trackLeft = std::floor(ctrlLeft + 88.0f);
            const float trackRight = trackLeft + Layout::kGaugeWidth;
            const float trackTop = full.top + (h - kTrackHitH) * 0.5f;
            row.sliderTrackBounds = D2D1::RectF(trackLeft, trackTop, trackRight, trackTop + kTrackHitH);
        } else {
            row.sliderTrackBounds = {0, 0, 0, 0};
        }
    }

    // 严格对齐 cdcommon.css 滚动条几何：1px 轨道在 listRight+8，5px 滑块以轨道为中心（listRight+6 .. +11）
    if (m_model.totalContentHeight > listHeight) {
        const float thumbH = std::max(44.0f, std::floor(listHeight * (listHeight / m_model.totalContentHeight)));
        const float thumbY = std::floor(listTop + (maxScroll > 0.0f ? (m_model.scrollOffset / maxScroll) * (listHeight - thumbH) : 0.0f));
        const float trackX = Layout::kListLeft + Layout::kListWidth + 8.0f;
        m_model.scrollbarTrackBounds = D2D1::RectF(trackX - 6.0f, listTop, trackX + 8.0f, listBottom);
        m_model.scrollbarThumbBounds = D2D1::RectF(trackX - 2.0f, thumbY, trackX + 3.0f, thumbY + thumbH);
    } else {
        m_model.scrollbarTrackBounds = {0, 0, 0, 0};
        m_model.scrollbarThumbBounds = {0, 0, 0, 0};
    }

    // 底部按键提示栏（锚定到视口底部 vp.KeyguideY()；录制热键或编辑文本时由提示条覆盖）
    m_model.keyguides.clear();
    if (m_model.capturingRowIndex != SIZE_MAX || m_model.isEditingText) {
        return;
    }
    const bool pad = (dev == InputDevice::Gamepad);
    auto makeKey = [&](unsigned vk, unsigned padBit) {
        if (pad) {
            const KeyIconRect r = PadIconRectForBit(padBit);
            return std::make_pair(AtlasId::Keyguide00, D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h));
        }
        const KeyIconRect r = KeyIconRectForVK(vk);
        return std::make_pair(AtlasId::Keyguide01, D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h));
    };

    const std::wstring lblSelect  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_select", "Select"));
    const std::wstring lblRestore = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_restore", "Restore"));
    const std::wstring lblSave    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save"));
    const std::wstring lblBack    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_back", "Back"));
    const std::wstring lblClose   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_close", "Close"));

    if (!m_model.inDetail) {
        // 对齐游戏 inputmap_common.xml：选择 = F / 手柄 X，关闭 = Esc / 手柄 B
        const auto kSel = makeKey('F', 14);
        const auto kCls = makeKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
        m_model.keyguides.push_back({ kCls.first, kCls.second, lblClose, OverlayAction::BackOrClose, {} });
    } else {
        // 对齐游戏 SettingsView.html：恢复默认 = R / 手柄 Y，选择 = F / 手柄 X，保存 = Tab / 手柄 Start，返回 = Esc / 手柄 B
        const auto kRes = makeKey('R', 15);
        const auto kSel = makeKey('F', 14);
        const auto kSav = makeKey(VK_TAB, 4);
        const auto kBck = makeKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kRes.first, kRes.second, lblRestore, OverlayAction::ResetDefault, {} });
        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
        m_model.keyguides.push_back({ kSav.first, kSav.second, lblSave, OverlayAction::SaveSettings, {} });
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    }

    float curRight = vp.KeyguideRight();
    const float barY = vp.KeyguideY();
    for (auto it = m_model.keyguides.rbegin(); it != m_model.keyguides.rend(); ++it) {
        const float srcW = std::max(1.0f, it->iconSrc.right - it->iconSrc.left);
        const float srcH = std::max(1.0f, it->iconSrc.bottom - it->iconSrc.top);
        const float iconW = Layout::kKeyguideIconH * (srcW / srcH);
        const float textW = std::max(36.0f, m_theme.MeasureTextWidth(it->label, m_theme.FormatKeyguide(), 260.0f));
        const float itemW = 12.0f + iconW + 8.0f + textW + 18.0f;
        it->bounds = D2D1::RectF(curRight - itemW, barY, curRight, barY + Layout::kKeyguideBarH);
        curRight -= itemW;
    }
}

bool UiController::ProcessInputs(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                                 const MouseState& mouse, const std::string& langCode) {
    if (m_model.capturingRowIndex != SIZE_MAX) {
        const auto res = OverlayInput::Instance().ConsumeKeybindCaptureResult();
        if (res.completed || res.cancelled) {
            if (res.completed && m_model.capturingRowIndex < m_model.rows.size()) {
                const auto& row = m_model.rows[m_model.capturingRowIndex];
                ModRegistry::Instance().SetItemTextValue(
                    row.mod_index, row.tab_index, row.sec_index, row.item_index, res.bindingStr);
                AutoSaveActiveMod();
            }
            m_model.capturingRowIndex = SIZE_MAX;
        }
        return true;
    }

    if (m_model.isEditingText) {
        ProcessTextEditInput(mouse);
        return true;
    }

    for (OverlayAction act : actions) {
        switch (act) {
            case OverlayAction::ToggleOpen:
                return false;

            case OverlayAction::BackOrClose:
                if (m_model.inDetail) {
                    ReturnToModList();
                    return true;
                }
                return false;

            case OverlayAction::NavUp:
                if (m_model.selectedRowIndex > 0) {
                    --m_model.selectedRowIndex;
                    m_model.EnsureValidFocus(-1);
                    m_model.ScrollFocusIntoView();
                }
                break;

            case OverlayAction::NavDown:
                if (m_model.selectedRowIndex + 1 < m_model.rows.size()) {
                    ++m_model.selectedRowIndex;
                    m_model.EnsureValidFocus(1);
                    m_model.ScrollFocusIntoView();
                }
                break;

            case OverlayAction::NavLeft:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], -1);
                }
                break;

            case OverlayAction::NavRight:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], 1);
                }
                break;

            case OverlayAction::Activate:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex]);
                }
                break;

            case OverlayAction::PrevTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::NextTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::ResetDefault:
                ResetCurrentPageDefaults(langCode);
                break;

            case OverlayAction::SaveSettings:
                SaveCurrentMod(langCode);
                break;

            default:
                break;
        }
    }

    if (mouse.rightClicked) {
        if (m_model.inDetail) {
            ReturnToModList();
            return true;
        }
        return false;
    }

    const float listHeight = vp.ListHeight();
    if (std::fabs(mouse.wheelDelta) > 0.01f) {
        const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
        m_model.targetScrollOffset = std::clamp(
            m_model.targetScrollOffset - mouse.wheelDelta * (Layout::kRowHeight + Layout::kRowGap) * 2.0f,
            0.0f, maxScroll);
    }

    if (mouse.moved && !m_model.isDraggingSlider && !m_model.isDraggingScrollbar) {
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            if (m_model.rows[i].IsFocusable() && PointInRect(mouse.x, mouse.y, m_model.rows[i].bounds)) {
                m_model.selectedRowIndex = i;
                break;
            }
        }
    }

    if (mouse.leftClicked) {
        if (m_model.inDetail && m_model.tabs.size() > 1u) {
            if (PointInRect(mouse.x, mouse.y, m_model.prevTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.nextTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
                if (PointInRect(mouse.x, mouse.y, m_model.tabs[i].bounds)) {
                    m_model.activeTabIndex = i;
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                    return true;
                }
            }
        }
        if (PointInRect(mouse.x, mouse.y, m_model.scrollbarTrackBounds)) {
            m_model.isDraggingScrollbar = true;
            m_model.scrollbarDragAnchorY = mouse.y;
            m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            if (!PointInRect(mouse.x, mouse.y, m_model.scrollbarThumbBounds)) {
                const float ratio = std::clamp((mouse.y - vp.ListTop()) / listHeight, 0.0f, 1.0f);
                const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
                m_model.targetScrollOffset = ratio * maxScroll;
                m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            }
            return true;
        }
        for (const auto& kg : m_model.keyguides) {
            if (PointInRect(mouse.x, mouse.y, kg.bounds)) {
                if (kg.action == OverlayAction::BackOrClose) {
                    if (m_model.inDetail) { ReturnToModList(); return true; }
                    return false;
                }
                if (kg.action == OverlayAction::ResetDefault) { ResetCurrentPageDefaults(langCode); return true; }
                if (kg.action == OverlayAction::SaveSettings) { SaveCurrentMod(langCode); return true; }
                if (kg.action == OverlayAction::Activate && m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex]);
                    return true;
                }
            }
        }
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            auto& row = m_model.rows[i];
            if (!row.IsFocusable() || !PointInRect(mouse.x, mouse.y, row.bounds)) continue;
            m_model.selectedRowIndex = i;

            if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
                row.kind == RowKind::Date || row.kind == RowKind::Time ||
                row.kind == RowKind::Dropdown || row.kind == RowKind::ColorChannel) {
                if (PointInRect(mouse.x, mouse.y, row.leftArrowBounds)) {
                    AdjustRowValue(row, -1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.rightArrowBounds)) {
                    AdjustRowValue(row, 1);
                    return true;
                }
            }
            if ((row.kind == RowKind::Date || row.kind == RowKind::Time) &&
                mouse.x > row.leftArrowBounds.right + 14.0f && mouse.x < row.rightArrowBounds.left - 14.0f) {
                const float boxW = (row.rightArrowBounds.left - 14.0f) - (row.leftArrowBounds.right + 14.0f);
                const std::uint8_t seg = static_cast<std::uint8_t>(std::clamp(
                    static_cast<int>((mouse.x - (row.leftArrowBounds.right + 14.0f)) / std::max(1.0f, boxW / 3.0f)), 0, 2));
                if (m_model.activeSegment != seg) {
                    m_model.activeSegment = seg;
                    return true;
                }
            }
            if (row.kind == RowKind::Slider || row.kind == RowKind::ColorChannel) {
                D2D1_RECT_F hitTrack = row.sliderTrackBounds;
                hitTrack.top -= 14.0f;
                hitTrack.bottom += 14.0f;
                if (PointInRect(mouse.x, mouse.y, hitTrack)) {
                    m_model.isDraggingSlider = true;
                    m_model.draggedRowIndex = i;
                    SetSliderFromMouseX(row, mouse.x);
                    return true;
                }
            }
            ActivateRow(row);
            return true;
        }
    }

    if (m_model.isDraggingSlider) {
        if (mouse.leftDown && m_model.draggedRowIndex < m_model.rows.size()) {
            SetSliderFromMouseX(m_model.rows[m_model.draggedRowIndex], mouse.x);
        }
        if (mouse.leftReleased || !mouse.leftDown) {
            m_model.isDraggingSlider = false;
            m_model.draggedRowIndex = SIZE_MAX;
        }
    }

    if (m_model.isDraggingScrollbar) {
        if (mouse.leftDown) {
            const float thumbH = std::max(44.0f, m_model.scrollbarThumbBounds.bottom - m_model.scrollbarThumbBounds.top);
            const float trackSpan = std::max(1.0f, listHeight - thumbH);
            const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
            const float dy = mouse.y - m_model.scrollbarDragAnchorY;
            m_model.targetScrollOffset = std::clamp(m_model.scrollbarDragStartOffset + (dy / trackSpan) * maxScroll, 0.0f, maxScroll);
        }
        if (mouse.leftReleased || !mouse.leftDown) {
            m_model.isDraggingScrollbar = false;
        }
    }

    return true;
}

namespace {

float EvalPiecewiseLinear(float t, const std::pair<float, float>* stops, std::size_t count) {
    if (count == 0) return 0.0f;
    if (t <= stops[0].first) return stops[0].second;
    for (std::size_t i = 1; i < count; ++i) {
        if (t <= stops[i].first) {
            const float span = std::max(1e-5f, stops[i].first - stops[i - 1].first);
            const float u = (t - stops[i - 1].first) / span;
            return stops[i - 1].second + (stops[i].second - stops[i - 1].second) * u;
        }
    }
    return stops[count - 1].second;
}

// tabbar.css @keyframes header-focus-light (1.5s infinite Linear)
float EvalHeaderFocusLight(ULONGLONG tickMs) {
    static constexpr std::pair<float, float> kStops[] = {
        {0.00f, 0.20f}, {0.10f, 0.15f}, {0.22f, 0.25f}, {0.34f, 0.22f},
        {0.42f, 0.30f}, {0.50f, 0.24f}, {0.62f, 0.27f}, {0.74f, 0.18f},
        {0.85f, 0.22f}, {0.92f, 0.15f}, {1.00f, 0.20f},
    };
    const float t = static_cast<float>(tickMs % 1500ULL) / 1500.0f;
    return EvalPiecewiseLinear(t, kStops, sizeof(kStops) / sizeof(kStops[0]));
}

// itemlist.css @keyframes ani-item-focus-line (0.8s infinite Linear: 1.0 -> 1.04 -> 1.0, normalized 0..1)
float EvalFocusLinePulse(ULONGLONG tickMs) {
    static constexpr std::pair<float, float> kStops[] = {
        {0.00f, 0.00f}, {0.30f, 0.75f}, {0.50f, 1.00f}, {0.70f, 0.75f}, {1.00f, 0.00f},
    };
    const float t = static_cast<float>(tickMs % 800ULL) / 800.0f;
    return EvalPiecewiseLinear(t, kStops, sizeof(kStops) / sizeof(kStops[0]));
}

} // namespace

bool UiController::RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                               const std::string& currentLanguage) {
    if (!dc || screenWidth <= 0.0f || screenHeight <= 0.0f) return true;

    m_theme.EnsureResources(dc, m_dwriteFactory, m_selfModule, currentLanguage);

    const ULONGLONG nowTick = GetTickCount64();
    if (m_model.openAnimStartTick == 0) m_model.openAnimStartTick = nowTick;
    const float openT = std::clamp(static_cast<float>(nowTick - m_model.openAnimStartTick) / 120.0f, 0.0f, 1.0f);
    const float openAlpha = 1.0f - (1.0f - openT) * (1.0f - openT);
    const float focusPulse = 0.0f;
    const float tabLightPulse = 0.24f;

    float clientW = screenWidth;
    float clientH = screenHeight;
    if (HWND attached = OverlayInput::Instance().GetAttachedWindow(); attached && IsWindow(attached)) {
        RECT crc{};
        if (GetClientRect(attached, &crc) && (crc.right - crc.left) > 0 && (crc.bottom - crc.top) > 0) {
            clientW = static_cast<float>(crc.right - crc.left);
            clientH = static_cast<float>(crc.bottom - crc.top);
        }
    }
    const ViewportMetrics vp = ComputeViewportMetrics(screenWidth, screenHeight, clientW, clientH);

    const InputDevice dev = OverlayInput::Instance().GetActiveDevice();
    MouseState mouse = OverlayInput::Instance().GetMouseStateAndClearEvents();
    MouseState virtualMouse = mouse;
    virtualMouse.x = vp.ScreenToVirtualX(mouse.x);
    virtualMouse.y = vp.ScreenToVirtualY(mouse.y);

    m_model.Rebuild(currentLanguage);
    ComputeLayout(vp, dev, currentLanguage);

    const auto actions = OverlayInput::Instance().ConsumePendingActions();
    if (!ProcessInputs(vp, actions, virtualMouse, currentLanguage)) {
        SaveAllModsSilent();
        return false;
    }

    m_model.Rebuild(currentLanguage);
    ComputeLayout(vp, dev, currentLanguage);

    // itemlist.css @keyframes focus-list-item-line (0.05s: 0%->66% opacity 0->1)
    if (m_model.animLastSelectedRow != m_model.selectedRowIndex) {
        m_model.animLastSelectedRow = m_model.selectedRowIndex;
        m_model.focusAnimStartTick = nowTick;
    }
    const float focusLineT = (m_model.focusAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.focusAnimStartTick) / 50.0f, 0.0f, 1.0f)
        : 1.0f;
    const float focusLineAlpha = std::clamp(focusLineT / 0.66f, 0.0f, 1.0f);

    std::size_t curHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            if (m_model.rows[i].IsFocusable() && PointInRect(virtualMouse.x, virtualMouse.y, m_model.rows[i].bounds)) {
                curHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredRow != curHover) {
        m_model.animLastHoveredRow = curHover;
        m_model.hoverAnimStartTick = nowTick;
    }
    const float hoverAlpha = (curHover != SIZE_MAX && m_model.hoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.hoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    if (m_model.animLastActiveTab != m_model.activeTabIndex) {
        m_model.animLastActiveTab = m_model.activeTabIndex;
        m_model.tabAnimStartTick = nowTick;
    }
    const float tabInProgress = (m_model.tabAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabAnimStartTick) / 200.0f, 0.0f, 1.0f)
        : 1.0f;

    std::size_t curTabHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.tabs[i].bounds)) {
                curTabHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredTab != curTabHover) {
        m_model.animLastHoveredTab = curTabHover;
        m_model.tabHoverAnimStartTick = nowTick;
    }
    const float tabHoverAlpha = (curTabHover != SIZE_MAX && m_model.tabHoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabHoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    std::size_t curKgHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.keyguides.size(); ++i) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.keyguides[i].bounds)) {
                curKgHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredKeyguide != curKgHover) {
        m_model.animLastHoveredKeyguide = curKgHover;
        m_model.keyguideHoverAnimTick = nowTick;
    }
    const float keyguideHoverAlpha = (curKgHover != SIZE_MAX && m_model.keyguideHoverAnimTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.keyguideHoverAnimTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    RenderContext ctx{};
    ctx.dc = dc;
    ctx.theme = &m_theme;
    ctx.model = &m_model;
    ctx.viewport = vp;
    ctx.device = dev;
    ctx.langCode = currentLanguage;
    ctx.mouseX = virtualMouse.x;
    ctx.mouseY = virtualMouse.y;
    ctx.mouseValid = virtualMouse.valid;
    ctx.openAlpha = openAlpha;
    ctx.focusPulse = focusPulse;
    ctx.focusLineAlpha = focusLineAlpha;
    ctx.hoverAlpha = hoverAlpha;
    ctx.tabInProgress = tabInProgress;
    ctx.tabHoverAlpha = tabHoverAlpha;
    ctx.tabLightPulse = tabLightPulse;
    ctx.keyguideHoverAlpha = keyguideHoverAlpha;

    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    Widgets::RenderBackdrop(ctx, screenWidth, screenHeight);

    // 纯透明度淡入淡出，不做上下平移动画
    const bool useFadeLayer = (openAlpha < 0.999f);
    if (useFadeLayer) {
        D2D1_LAYER_PARAMETERS lp{};
        lp.contentBounds = D2D1::RectF(0.0f, 0.0f, screenWidth, screenHeight);
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.opacity = openAlpha;
        dc->PushLayer(lp, nullptr);
    }

    dc->SetTransform(D2D1::Matrix3x2F::Scale(vp.scale, vp.scale) *
                     D2D1::Matrix3x2F::Translation(vp.originX, vp.originY));
    Widgets::RenderChromeAndTabbar(ctx);
    Widgets::RenderSettingList(ctx);
    Widgets::RenderDetailsPanel(ctx);
    Widgets::RenderKeyguideBar(ctx);
    Widgets::RenderCursor(ctx);

    if (useFadeLayer) {
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->PopLayer();
    }
    return true;
}

} // namespace cmm::ui
