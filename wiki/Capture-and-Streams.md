# Screenshots & GPU Frame Streams

Crimson Mod Menu provides asynchronous screenshot capture through request_screenshot and zero-CPU-copy GPU frame streams through set_frame_stream on the shared CrimsonModMenuApiV1 function table (API v1 and registration ABI v1). Both APIs require a registered mod_id and support three capture tiers.

## Capture sources

| Source constant | Included layers | Excluded layers |
| --- | --- | --- |
| CRIMSON_CAPTURE_SOURCE_NO_UI | Game 3D scene and post-processing only | Game UI, Crimson Mod Menu UI, and mod overlays |
| CRIMSON_CAPTURE_SOURCE_GAME_UI | Game 3D scene and game UI | Crimson Mod Menu UI and mod overlays |
| CRIMSON_CAPTURE_SOURCE_ALL_UI | Game 3D scene, game UI, Crimson Mod Menu UI, and included mod overlays | Excluded pages and layers |

CRIMSON_CAPTURE_SOURCE_NO_UI captures before the game UI pass writes to the active UI render target. CRIMSON_CAPTURE_SOURCE_GAME_UI captures after game UI finishes and before Crimson Mod Menu and mod overlays draw. CRIMSON_CAPTURE_SOURCE_ALL_UI captures after included controls and overlays finish, before excluded content.

## Asynchronous screenshots (CPU readback)

request_screenshot queues a one-shot GPU copy into a bounded host readback queue and invokes on_complete on a background worker thread after the GPU fence completes. The game render loop never stalls waiting for readback.

The host performs no tone mapping, scaling, or pixel format conversion. Inspect dxgi_format, stride, byte_count, hdr_mode, and paper_white_nits inside on_complete and handle HDR content yourself.

| Field | Type | Meaning |
| --- | --- | --- |
| dxgi_format | uint32_t | Raw DXGI_FORMAT of the captured texture, such as 87 for B8G8R8A8_UNORM, 28 for R8G8B8A8_UNORM, 24 for R10G10B10A2_UNORM, or 10 for R16G16B16A16_FLOAT |
| stride | uint32_t | D3D12 readback row pitch in bytes, which may exceed width times bytes per pixel |
| byte_count | uint32_t | Total size of the raw buffer equal to stride times height |
| hdr_mode | uint32_t | 0 for SDR, 1 for linear scRGB FP16, or 2 for HDR10 PQ |
| paper_white_nits | float | SDR reference paper-white luminance in nits |
| pixels | const uint8_t* | Pointer to raw GPU readback bytes, valid only until on_complete returns |

Possible completion status values are CRIMSON_CAPTURE_STATUS_OK (0), CRIMSON_CAPTURE_STATUS_UNAVAILABLE (1), CRIMSON_CAPTURE_STATUS_FAILED (2), and CRIMSON_CAPTURE_STATUS_CANCELLED (3).

## GPU-only frame streams (video encoding)

set_frame_stream registers or updates a named GPU-only stream backed by a VRAM texture ring in DEFAULT heap memory. No CPU pixel readback or format conversion occurs, keeping per-frame overhead minimal for real-time video encoding.

After each frame's copy command list is submitted, the host signals a fence and passes a CrimsonGpuFrame to on_frame. The d3d12_resource texture is left in D3D12_RESOURCE_STATE_COMMON so you can feed it directly into a D3D12 Video Encode queue, compute shader, NVENC D3D12, or AMF.

For an editor, recorder or OBS sender, enqueue a copy to a texture you own on the supplied direct queue before on_frame returns. That queue already orders the producer copy before yours. Signal your own fence after the copy and keep the destination alive until both the copy and your last consumer finish. Draw the editor controls separately after sending the clean texture. A busy ring can drop frames. Use timestamp_qpc for pacing and audio alignment.

CRIMSON_STREAM_FLAG_SHARED_HANDLE requests NT handles for the texture and fence. Check both handles before opening them. A producer fence only tells you when the frame is ready. Opening a handle or retaining a resource reference does not prevent the next frame from overwriting the pixels. For asynchronous work on a different queue, share the private copy and its completion fence instead. Never close host handles.

| Field | Type | Meaning |
| --- | --- | --- |
| d3d12_device | void* | Owning ID3D12Device pointer |
| d3d12_command_queue | void* | ID3D12CommandQueue pointer that executed the copy |
| d3d12_resource | void* | GPU-resident ID3D12Resource pointer in D3D12_RESOURCE_STATE_COMMON |
| d3d12_fence | void* | ID3D12Fence pointer signaling copy completion |
| fence_value | uint64_t | Target value to wait on before reading d3d12_resource |
| shared_handle | void* | Host-owned NT shared handle for d3d12_resource when CRIMSON_STREAM_FLAG_SHARED_HANDLE is set |
| fence_shared_handle | void* | Host-owned NT shared handle for d3d12_fence when CRIMSON_STREAM_FLAG_SHARED_HANDLE is set |
| dxgi_format, hdr_mode, paper_white_nits | uint32_t, uint32_t, float | Active format and HDR metadata for encoder configuration and color handling |

## Preview pages and capture exclusion

Use open_custom_page_ex with CRIMSON_PAGE_PREVIEW on an enabled, registered mod. This transparent fullscreen canvas uses the host cursor and the full logical viewport. The host omits the Back hint and sends CRIMSON_NAV_BACK to the page for the mod to handle. To reuse the opening shortcut, see [preview hotkey listeners](Hotkeys.md#trigger-behavior--callback-event). Provide an exit action that calls close_custom_page. The menu toggle still closes the page. Opening from the game returns to the game. Opening from a menu returns to that menu.

Set capture exclusion before submitting the first frame. Call set_capture_exclusion with your mod ID, a registered command layer ID and 1 to show that layer only after all three capture points. Pass a null layer ID for the active preview page including its texture, controls and cursor. Zero restores inclusion. A page starts included on each open. Unknown targets, wrong owners and present callbacks return 0. Success returns 1. The change affects every Crimson Mod Menu screenshot and stream, including other subscribers. The desktop and external recording tools can still see excluded content. Send a separate clean or edited texture to an external consumer.

Publish an already completed ID3D12Resource in COMMON with set_page_texture. Use a single sample, one mip, one slice and the exact display device, size and format. Use a dedicated ID3D12Fence per texture. Choose a new release value above its completed value and below UINT64_MAX. A return of 1 accepts the reference. A mismatched display target skips the copy. A return of 0 rejects the submission, for example on an inactive page, invalid owner, shape or fence. Never wait for a rejected submission. The host signals the release value after replacement or removal and retirement of outstanding frames. Do not overwrite or republish a buffer before its own release. Poll a pool and drop a frame when busy. Clear with a null texture, null fence and zero before closing. Keep producer resources alive until all your GPU work completes.

## Preview input

With open_custom_page_ex, combine CRIMSON_PAGE_PREVIEW with CRIMSON_PAGE_GAME_CONTROLS to let the player move with the keyboard or controller while the preview retains the mouse. Closing or replacing the page ends that policy. Use this for a running scene, with text editing and key capture closed. CRIMSON_PAGE_RETURN_TO_GAME closes the preview directly to gameplay even when launched from the menu. Both flags require CRIMSON_PAGE_PREVIEW. A host that does not recognize the flags rejects the request.

Use the forward_preview_click slot of the same CrimsonModMenuApiV1 table with API v1 and registration ABI v1. Check struct_size and the function pointer. During the preview owner's on_input callback for CRIMSON_INPUT_MOUSE_DOWN with mouse_button 1, subtract the displayed image origin, divide by its dimensions, then apply the crop origin and extent. Skip clicks outside the image. Pass the owner ID and normalized game client coordinates in the inclusive range 0 to 1. The matching owner's first attempt consumes that press even if its coordinates are invalid. Deferred calls, repeated attempts and other owners return 0. An inactive window, text editing or a queue failure also returns 0.

A return value of 1 means the request was queued. It does not guarantee a game action. The window must still be active when the click is delivered. The game receives a pointer move, left press and release through its window messages. Games relying on raw mouse state may ignore them. This operation cannot hold a button or simulate a drag.

## Drawing on a private texture

Use draw_to_texture_d3d11 on a dedicated worker that owns its D3D11 device and immediate context. Supply a registered mod ID, an ID3D11Texture2D with render target binding and a command array of 1 through CRIMSON_DRAW_MAX_COMMANDS elements. Use BGRA8 or RGBA8 UNORM with one mip, one slice and one sample. The host draws over existing pixels and clears pipeline state. The call returns 1 after recording and 0 for unsupported textures, invalid commands, editor widgets, requests for the game background, nested drawing callbacks or unavailable rendering resources. No CPU transfer of the target pixels is required. Synchronize other devices before reuse. Release the worker cache on that same thread with a null target, null commands and count zero.

The examples use the same CrimsonModMenuApiV1 table, API v1 and registration ABI v1. Use current headers. Initialize the session or client, register your mod, open its preview and allocate buffers before calling these functions. PaintFrame draws a red mark on a private texture. PublishPreview accepts a separate finished display image. Handle a zero result by skipping the frame. Keep configuration in your own state, load it before opening, save it on exit and stop callbacks before unregistering. Neither function persists settings.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include "crimson_mod_menu.hpp"

int PublishPreview(crimson::v1::ModHostSession& session, const char* owner, void* image,
                   void* release, uint64_t serial) {
    const CrimsonModMenuApiV1* api = &session.Api();
    if (!api || !owner || !image || !release ||
        !CRIMSON_API_HAS(*api, set_capture_exclusion) ||
        !CRIMSON_API_HAS(*api, set_page_texture)) return 0;
    if (!api->set_capture_exclusion(owner, NULL, 1)) return 0;
    return api->set_page_texture(owner, image, release, serial);
}

int PaintFrame(crimson::v1::ModHostSession& session, const char* owner, void* target) {
    const CrimsonModMenuApiV1* api = &session.Api();
    if (!api || !owner || !target ||
        !CRIMSON_API_HAS(*api, draw_to_texture_d3d11)) return 0;
    CrimsonDrawCommand mark = {};
    mark.kind = CRIMSON_DRAW_FILL_RECT;
    mark.right = 48;
    mark.bottom = 12;
    mark.color.r = mark.color.a = 255;
    return api->draw_to_texture_d3d11(owner, target, &mark, 1);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include "crimson_mod_menu.hpp"

int PublishPreview(crimson::Client& client, const char* owner, void* image,
                   void* release, uint64_t serial) {
    const CrimsonModMenuApiV1* api = &client.Api();
    if (!api || !owner || !image || !release ||
        !CRIMSON_API_HAS(*api, set_capture_exclusion) ||
        !CRIMSON_API_HAS(*api, set_page_texture)) return 0;
    if (!api->set_capture_exclusion(owner, NULL, 1)) return 0;
    return api->set_page_texture(owner, image, release, serial);
}

int PaintFrame(crimson::Client& client, const char* owner, void* target) {
    const CrimsonModMenuApiV1* api = &client.Api();
    if (!api || !owner || !target ||
        !CRIMSON_API_HAS(*api, draw_to_texture_d3d11)) return 0;
    CrimsonDrawCommand mark = {};
    mark.kind = CRIMSON_DRAW_FILL_RECT;
    mark.right = 48;
    mark.bottom = 12;
    mark.color.r = mark.color.a = 255;
    return api->draw_to_texture_d3d11(owner, target, &mark, 1);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int PublishPreview(const CrimsonModMenuApiV1* api, const char* owner, void* image,
                   void* release, uint64_t serial) {
    if (!api || !owner || !image || !release ||
        !CRIMSON_API_HAS(*api, set_capture_exclusion) ||
        !CRIMSON_API_HAS(*api, set_page_texture)) return 0;
    if (!api->set_capture_exclusion(owner, NULL, 1)) return 0;
    return api->set_page_texture(owner, image, release, serial);
}

int PaintFrame(const CrimsonModMenuApiV1* api, const char* owner, void* target) {
    if (!api || !owner || !target ||
        !CRIMSON_API_HAS(*api, draw_to_texture_d3d11)) return 0;
    CrimsonDrawCommand mark = {0};
    mark.kind = CRIMSON_DRAW_FILL_RECT;
    mark.right = 48;
    mark.bottom = 12;
    mark.color.r = mark.color.a = 255;
    return api->draw_to_texture_d3d11(owner, target, &mark, 1);
}
```

<!-- sdk-tabs:end -->

## Examples

All three SDK forms below share the same CrimsonModMenuApiV1 function table, API v1, and registration ABI v1.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include "crimson_mod_menu.hpp"

void OnScreenshot(uint32_t status, const CrimsonCapturedFrame* frame, void*) {
    if (status != CRIMSON_CAPTURE_STATUS_OK || !frame || !frame->pixels) return;
    // Handle raw frame->pixels using frame->dxgi_format, frame->stride, frame->hdr_mode, and frame->paper_white_nits.
}

void OnGpuStreamFrame(const CrimsonGpuFrame* frame, void*) {
    if (!frame || !frame->d3d12_resource) return;
    // Queue a private copy on the supplied direct queue before returning.
}

void StartCapture(crimson::App& app) {
    CrimsonScreenshotRequest shot{};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = &OnScreenshot;
    app.RequestScreenshot(shot);

    CrimsonFrameStreamConfig stream{};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_GAME_UI;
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
    // Copy raw bytes using frame->stride and process HDR according to frame->hdr_mode.
}

void OnGpuStreamFrameLegacy(const CrimsonGpuFrame* frame, void*) {
    if (!frame || !frame->d3d12_resource) return;
    // Queue a private copy on the supplied direct queue before returning.
}

bool StartCaptureLegacy(crimson::Mod& mod) {
    CrimsonScreenshotRequest shot{};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = &OnScreenshotLegacy;
    const bool shotOk = mod.RequestScreenshot(shot);

    CrimsonFrameStreamConfig stream{};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_GAME_UI;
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
    /* Copy raw bytes using frame->stride and handle HDR per frame->dxgi_format and frame->hdr_mode. */
}

static void OnGpuStreamFrameC(const CrimsonGpuFrame* frame, void* user) {
    (void)user;
    if (!frame || !frame->d3d12_resource) return;
    /* Queue a private copy on the supplied direct queue before returning. */
}

int StartCaptureC(const CrimsonModMenuApiV1* api, const char* mod_id) {
    if (!api || !mod_id) return 0;
    if (!CRIMSON_API_HAS(*api, request_screenshot) || !CRIMSON_API_HAS(*api, set_frame_stream)) return 0;

    CrimsonScreenshotRequest shot = {0};
    shot.struct_size = sizeof(shot);
    shot.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    shot.on_complete = OnScreenshotC;
    if (!api->request_screenshot(mod_id, &shot)) return 0;

    CrimsonFrameStreamConfig stream = {0};
    stream.struct_size = sizeof(stream);
    stream.source = CRIMSON_CAPTURE_SOURCE_GAME_UI;
    stream.flags = CRIMSON_STREAM_FLAG_SHARED_HANDLE;
    stream.max_fps = 60;
    stream.on_frame = OnGpuStreamFrameC;
    return api->set_frame_stream(mod_id, "video_encode", &stream);
}
```

<!-- sdk-tabs:end -->

## Safety & lifetime rules

1. Never block the game thread inside on_frame waiting on fence_value; wait on your own encode or compute queue instead.
2. Never call CloseHandle on shared_handle or fence_shared_handle; the host owns both handles and closes them when resizing or shutting down.
3. Never assume 8-bit SDR pixels; always inspect dxgi_format, hdr_mode, and paper_white_nits before encoding or saving to disk.
4. Call set_frame_stream with NULL config to stop and drain a stream before freeing stream user_data, or rely on unregister_mod which cancels pending screenshots and drains all active streams before returning.
