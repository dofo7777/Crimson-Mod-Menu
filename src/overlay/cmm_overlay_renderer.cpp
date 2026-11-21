#include "cmm_overlay_renderer.h"

// 本文件：OverlayRenderer 门面实现 —— 全部转发给 ui::UiController
// This file: implements the OverlayRenderer facade — every call is forwarded to ui::UiController.

namespace cmm {

// 返回全局单例
// Return the global singleton
OverlayRenderer& OverlayRenderer::Instance() {
    static OverlayRenderer s_instance;
    return s_instance;
}

// 初始化内部控制器
// Initialize the internal controller
bool OverlayRenderer::Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule) {
    return m_controller.Initialize(dc, dwriteFactory, selfModule);
}

// 释放内部控制器资源
// Release the internal controller resources
void OverlayRenderer::Release() {
    m_controller.Release();
}

// 渲染一帧并透传返回值（false 表示请求关闭菜单）
// Render one frame and pass through the result (false requests closing the menu)
bool OverlayRenderer::RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                                  const std::string& currentLanguage) {
    return m_controller.RenderFrame(dc, screenWidth, screenHeight, currentLanguage);
}

} // namespace cmm
