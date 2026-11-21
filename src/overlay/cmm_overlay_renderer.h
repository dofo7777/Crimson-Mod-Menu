#pragma once

#include "ui/cmm_ui_controller.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

#include <cstddef>
#include <string>

namespace cmm {

// 叠加层 UI 渲染器对外门面（内部委托给组件化 ui::UiController）
class OverlayRenderer {
public:
    static OverlayRenderer& Instance();

    bool Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule);
    void Release();

    bool RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                     const std::string& currentLanguage);

    bool IsInDetail() const noexcept { return m_controller.IsInDetail(); }
    std::size_t GetCurrentTabIndex() const noexcept { return m_controller.GetCurrentTabIndex(); }
    std::size_t GetSelectedRowIndex() const noexcept { return m_controller.GetSelectedRowIndex(); }
    void ReturnToModList() { m_controller.ReturnToModList(); }
    void NotifyOpened() { m_controller.NotifyOpened(); }

private:
    OverlayRenderer() = default;
    ~OverlayRenderer() { Release(); }

    ui::UiController m_controller;
};

} // namespace cmm
