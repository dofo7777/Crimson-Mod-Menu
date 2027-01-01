# Rendering and display

Crimson Mod Menu renders through UI Hook on Direct3D 12. See [drawing layers](Overlays.md) for callback responsibilities and the conditions for submitting a layer. An API table member can be present even when the active renderer cannot provide a particular effect. Prepare a fallback and check the result of the actual request.

The public backend is CRIMSON_OVERLAY_BACKEND_PRESENT. The native callback receives the application swap chain and direct queue before command layers run. Use the objects only during the callback, release buffer references on before_resize and never call Present or resize the chain yourself. The callback can run on a different thread from one frame to the next. Keep all borrowed objects and draw commands within their callback.

## Drawing command support

The SDK collects commands and submits them through the existing CrimsonModMenuApiV1 table. The host copies command data synchronously, so arrays and strings only need to remain valid until submit_draw_commands returns. The same public submission entry is used by the compact performance overlay.

| Capability | Current behavior |
| --- | --- |
| Text, lines, rectangles, rounded rectangles, ellipses, BGRA images and polygon paths | Supported by both routes. Text uses the active game-language font stack and then installed font fallback. |
| Rectangular, elliptical and polygon clip scopes | Both GPU routes support eight combined nested scopes, including up to four polygon paths with at most 32 vertices each. Ellipse and polygon edges receive one pixel antialiasing. |
| Affine transform and opacity scopes | GPU batches and custom drawing callbacks accept these scopes. Opacity applies per primitive outside an isolated layer. |
| Two-stop linear gradient | Supported by the Surface callback and GPU batch. |
| Radial and conic gradients, repeat and mirror tiling | The GPU batch implements these modes through the paint parameters. |
| Normal, Multiply, Screen, Add, DstOut, DstIn and SrcIn blending | Applied by the GPU command batch when supplied through CrimsonDrawPaint. |
| Layer bounds and opacity | Both routes accept layer scopes. The Surface callback clips the bounded area and applies opacity per primitive, and the GPU batch isolates the content offscreen and composites it back. |
| Indexed textured meshes | GPU command batches draw textured triangles with per-vertex positions, UV coordinates and colors. |
| Layer filter chains, including blur, shadow, tint, noise and color matrix | Native GPU rendering applies the filter chain to a bounded layer and composites it back with group opacity. |
| Game-frame backdrop sampling | Supported on UI Hook. |
| Named offscreen surfaces | GPU command batches can draw into @aux and @aux2 and sample their contents. The public API provides no CPU pixel readback. |

Check the return value of every submission. A failed submission means the requested command batch was not accepted; draw a fallback only when the mod can preserve the intended behavior. Do not assume a declared enum or a populated function-table slot means the active renderer implements the effect. The table above describes behavior currently observable by mods.

## Text and scale

The menu chooses the game font for the active language and falls back to installed fonts. For host-rendered text use a null custom_font_family. Overlay positions use screen pixels. The menu, custom rows and custom pages use virtual coordinates and scale with the viewport. See [fonts](Fonts.md) and [custom pages](Pages.md).

## HDR output

Overlay render contexts report hdr_mode (0 for SDR, 1 for scRGB, 2 for HDR10 PQ) and paper_white_nits so a mod can adapt its colors; see [render callback](Overlays.md#render-callback). Native HDR10 batches are composited in linear light: the host decodes the scene and the overlay into linear light, blends there, and encodes the final PQ value, so panels and text keep their intended contrast in HDR10 instead of being composited as raw SDR values.

## Screenshots & GPU frame streams

Crimson Mod Menu exposes asynchronous screenshot capture through request_screenshot and zero-CPU-copy GPU frame streams through set_frame_stream on the same CrimsonModMenuApiV1 table (API v1 and registration ABI v1). Both APIs support three capture sources: CRIMSON_CAPTURE_SOURCE_NO_UI (excluding game UI, Crimson Mod Menu UI, and mod overlays), CRIMSON_CAPTURE_SOURCE_GAME_UI (including the game scene and game UI, excluding Crimson Mod Menu UI and mod overlays), and CRIMSON_CAPTURE_SOURCE_ALL_UI (including the game scene, game UI, Crimson Mod Menu UI, and mod overlays). See [Screenshots & GPU frame streams](Capture-and-Streams.md) for full details, raw pixel HDR rules, and shared-handle video encoding guidance.

| Capability | Delivery model & format | HDR & ownership rules |
| --- | --- | --- |
| request_screenshot | Queued GPU copy followed by background CPU readback delivering raw pixels in CrimsonCapturedFrame | No tone mapping, scaling, or pixel conversion is applied; inspect dxgi_format, hdr_mode, and paper_white_nits and copy pixels before returning |
| set_frame_stream | GPU-only VRAM ring delivering CrimsonGpuFrame with d3d12_resource in D3D12_RESOURCE_STATE_COMMON, d3d12_fence, and fence_value | Wait on fence_value on your own GPU or video encode queue before reading; set CRIMSON_STREAM_FLAG_SHARED_HANDLE to also receive host-owned shared_handle and fence_shared_handle for D3D11 or Media Foundation encoders |

Both APIs require a registered mod_id. Unregistering the mod cancels pending screenshots with CRIMSON_CAPTURE_STATUS_CANCELLED and drains active frame-stream callbacks before unregister_mod returns. Never call CloseHandle on shared_handle or fence_shared_handle, and never block the game thread waiting on fence_value inside on_frame.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include "crimson_mod_menu.hpp"

void OnScreenshot(uint32_t status, const CrimsonCapturedFrame* frame, void*) {
    if (status != CRIMSON_CAPTURE_STATUS_OK || !frame || !frame->pixels) return;
    // Inspect frame->dxgi_format, frame->hdr_mode (0=SDR, 1=scRGB, 2=HDR10 PQ), and frame->paper_white_nits.
}

void OnGpuStreamFrame(const CrimsonGpuFrame* frame, void*) {
    if (!frame || !frame->d3d12_resource) return;
    // Feed frame->d3d12_resource (D3D12_RESOURCE_STATE_COMMON) into D3D12 Video Encode or NVENC
    // after waiting on frame->d3d12_fence >= frame->fence_value on your encode queue.
}

void StartCaptureExamples(crimson::App& app) {
    CrimsonScreenshotRequest shot{};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = &OnScreenshot;
    app.RequestScreenshot(shot);

    CrimsonFrameStreamConfig stream{};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    stream.flags = CRIMSON_STREAM_FLAG_SHARED_HANDLE;
    stream.max_fps = 60;
    stream.on_frame = &OnGpuStreamFrame;
    app.SetFrameStream("video_encode", stream);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include "crimson_mod_menu.hpp"

void OnScreenshotLegacy(uint32_t status, const CrimsonCapturedFrame* frame, void*) {
    if (status != CRIMSON_CAPTURE_STATUS_OK || !frame || !frame->pixels) return;
    // Handle frame->dxgi_format and frame->hdr_mode before saving or encoding.
}

void OnGpuStreamFrameLegacy(const CrimsonGpuFrame* frame, void*) {
    if (!frame || !frame->d3d12_resource) return;
    // Schedule GPU encode work waiting on frame->d3d12_fence >= frame->fence_value.
}

bool StartCaptureExamplesLegacy(crimson::Mod& mod) {
    CrimsonScreenshotRequest shot{};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = &OnScreenshotLegacy;
    const bool shotOk = mod.RequestScreenshot(shot);

    CrimsonFrameStreamConfig stream{};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    stream.flags = CRIMSON_STREAM_FLAG_SHARED_HANDLE;
    stream.max_fps = 60;
    stream.on_frame = &OnGpuStreamFrameLegacy;
    return shotOk && mod.SetFrameStream("video_encode", stream);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

static void OnScreenshotC(uint32_t status, const CrimsonCapturedFrame* frame, void* user) {
    (void)user;
    if (status != CRIMSON_CAPTURE_STATUS_OK || !frame || !frame->pixels) return;
    /* Handle raw pixels using frame->dxgi_format, frame->hdr_mode, and frame->paper_white_nits. */
}

static void OnGpuStreamFrameC(const CrimsonGpuFrame* frame, void* user) {
    (void)user;
    if (!frame || !frame->d3d12_resource) return;
    /* Wait for frame->d3d12_fence >= frame->fence_value on an encode queue, or open frame->shared_handle in D3D11. */
}

int StartCaptureExamplesC(const CrimsonModMenuApiV1* api, const char* mod_id) {
    if (!api || !mod_id) return 0;
    if (!CRIMSON_API_HAS(*api, request_screenshot) || !CRIMSON_API_HAS(*api, set_frame_stream)) return 0;

    CrimsonScreenshotRequest shot = {0};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = OnScreenshotC;
    if (!api->request_screenshot(mod_id, &shot)) return 0;

    CrimsonFrameStreamConfig stream = {0};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    stream.flags = CRIMSON_STREAM_FLAG_SHARED_HANDLE;
    stream.max_fps = 60;
    stream.on_frame = OnGpuStreamFrameC;
    return api->set_frame_stream(mod_id, "video_encode", &stream);
}
```

<!-- sdk-tabs:end -->

## Verifying display and performance

Test the same view with the menu closed and open. Keep resolution, HDR mode, frame generation and Wine or Proton version fixed between comparisons. Verify the menu and registered overlays after changing window size and restarting the game with each renderer. In HDR, check text contrast and panel colors against the same scene before and after changing display mode.

Enable Record performance diagnostics to compare the host and mod drawing costs separately. The compact performance overlay shows the current readings. For a rendering problem include the frame generation settings, display mode and the affected view. See [performance diagnostics](Usage.md#read-performance-diagnostics) and [troubleshooting](Troubleshooting.md).
