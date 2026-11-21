#include "cmm_overlay_renderer.h"

namespace cmm {

OverlayRenderer& OverlayRenderer::Instance() {
    static OverlayRenderer s_instance;
    return s_instance;
}

bool OverlayRenderer::Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule) {
    return m_controller.Initialize(dc, dwriteFactory, selfModule);
}

void OverlayRenderer::Release() {
    m_controller.Release();
}

bool OverlayRenderer::RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                                  const std::string& currentLanguage) {
    return m_controller.RenderFrame(dc, screenWidth, screenHeight, currentLanguage);
}

} // namespace cmm
