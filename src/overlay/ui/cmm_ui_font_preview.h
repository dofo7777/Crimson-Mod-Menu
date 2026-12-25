#pragma once
#include "../../core/cmm_background_task.h"
#include "rendering/cmm_gfx.h"
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

namespace cmm::ui {
struct FontPreviewRequest {
    std::wstring family;
    std::wstring sample;
    std::string language;
    bool allowGameFont = false;
    uint64_t revision = 0;
    float width = 0, height = 0;
    float scaleX = 1, scaleY = 1;
    float phaseX = 0, phaseY = 0;
    bool operator==(const FontPreviewRequest&) const = default;
};

struct FontPreviewPixels {
    UINT width = 0, height = 0;
    float offsetX = 0, offsetY = 0;
    std::vector<BYTE> pixels;
};

// 任务只传递独立请求和像素；渲染目标及位图始终由界面线程管理。
// Tasks exchange independent requests and pixels only; render targets and bitmaps stay on the UI thread.
struct FontPreviewState {
    FontPreviewRequest request;
    BackgroundTask<FontPreviewPixels> task;
    Microsoft::WRL::ComPtr<gfx::Bitmap> bitmap;
    gfx::Surface* target = nullptr;
    bool uploadAttempted = false;
    // 上传失败后的已重试次数与下次允许重试的节拍（线性退避），避免一次设备资源创建失败让预览永久空白
    // Retry count and next allowed retry tick (linear backoff) after an upload failure, so a single
    // device-resource creation failure does not leave the preview blank forever
    unsigned uploadAttempts = 0;
    ULONGLONG nextUploadTick = 0;
};

void DrawFontPreview(FontPreviewState& state, gfx::Surface* dc,
                     FontPreviewRequest request, const gfx::Rect& bounds, bool frozen);

#ifdef CMM_UNIT_TESTS
// 替换耗时后端以验证阻塞与过期结果；生产路径完整执行字体解析和光栅化。
// Replace the costly backend to test blocking and stale results; production resolves and rasterizes the font fully.
void SetFontPreviewRendererForTests(FontPreviewPixels (*render)(const FontPreviewRequest&));
#endif
}
