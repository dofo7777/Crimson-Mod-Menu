#pragma once

#include "cmm_ui_model.h"
#include "cmm_ui_theme.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

#include <string>
#include <vector>

namespace cmm::ui {

// 模组菜单 UI 控制器：负责响应式视口布局、键鼠/手柄/滚动条/滑块/多行文本与 IME 交互、组件渲染调度
class UiController {
public:
    UiController() = default;
    ~UiController() { Release(); }

    bool Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule);
    void Release();

    bool RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                     const std::string& currentLanguage);

    void NotifyOpened();
    void ReturnToModList();

    bool IsInDetail() const noexcept { return m_model.inDetail; }
    std::size_t GetCurrentTabIndex() const noexcept { return m_model.activeTabIndex; }
    std::size_t GetSelectedRowIndex() const noexcept { return m_model.selectedRowIndex; }

private:
    void ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode);
    bool ProcessInputs(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                       const MouseState& mouse, const std::string& langCode);
    void ProcessTextEditInput(const MouseState& mouse);

    void DeleteSelectedText();
    void InsertTextAtCaret(const std::string& utf8, std::size_t maxLen);
    void MoveCaretVertical(int lineDelta, bool extendSelection);

    void AdjustRowValue(DisplayRow& row, int direction);
    void SetSliderFromMouseX(DisplayRow& row, float virtualMouseX);
    void ActivateRow(DisplayRow& row);
    void CommitTextEdit();
    void CancelTextEdit();
    void ResetCurrentPageDefaults(const std::string& langCode);
    void SaveCurrentMod(const std::string& langCode);
    void AutoSaveActiveMod();
    void SaveAllModsSilent();

    IDWriteFactory* m_dwriteFactory = nullptr;
    HMODULE         m_selfModule = nullptr;
    UiTheme         m_theme;
    UiModel         m_model;
};

} // namespace cmm::ui
