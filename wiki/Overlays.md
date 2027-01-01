# Drawing layers

See [drawing on a private texture](Capture-and-Streams.md#drawing-on-a-private-texture) and [preview pages and capture exclusion](Capture-and-Streams.md#preview-pages-and-capture-exclusion).

Crimson Mod Menu draws overlays below the menu. Overlay layers draw mod content over the game scene and can remain active while the settings menu is closed. Register the mod first, load its configuration and keep the negotiated CrimsonModMenuApiV1 alive until callbacks finish. Check each new operation with CRIMSON_API_HAS. A successful call returns 1. A failure returns 0.

The examples cover three integration styles: crimson::App for new work, crimson::Client and crimson::Mod for a 1.1.0 integration, and the CrimsonModMenuApiV1 table for C. Existing registration remains compatible. See [drawing compatibility](#compatibility) for migration.

## Which backend draws my layer?

Crimson Mod Menu 2.2.4 draws the menu and all registered layers through UI Hook on Direct3D 12. Existing mods keep the same registration and callbacks. The public backend value remains CRIMSON_OVERLAY_BACKEND_PRESENT for compatibility. See [Rendering](Rendering.md#drawing-command-support) for supported commands and limitations.

| Result | Meaning |
| --- | --- |
| CRIMSON_OVERLAY_BACKEND_UNKNOWN | The host has yet to select a backend or has released it. A later query can report the selection. |
| CRIMSON_OVERLAY_BACKEND_PRESENT | The host uses the game swap chain via [UI Hook](Rendering.md). Both callback types run on eligible game UI frames. |
| CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION | Legacy enum value retained for ABI compatibility; the current host runs UI Hook exclusively. |

A diagnostic panel can optionally report the current backend by calling get_overlay_backend on the negotiated CrimsonModMenuApiV1 table. It takes no parameters and returns a value that the caller owns. It can be queried from any thread while the host is loaded. A saved renderer change takes effect after the next game restart. Use these helpers to show a backend label after mod initialization. Drawing continues with the callback context whenever the backend is unknown or the query is unavailable. A successful layer registration does not guarantee that every optional drawing effect is supported; check the result of each command submission and keep an appropriate fallback.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const char* OverlayBackendLabel(const crimson::App& app) {
    switch (app.Client().GetOverlayBackend()) {
        case CRIMSON_OVERLAY_BACKEND_PRESENT: return "Present";
        case CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION: return "DirectComposition";
        default: return "Unknown";
    }
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// The query also exists on crimson::Client, so a Client and Mod integration needs no extra code.
// An older host without the slot reports CRIMSON_OVERLAY_BACKEND_UNKNOWN.
const char* OverlayBackendLabel(const crimson::Client& client) {
    switch (client.GetOverlayBackend()) {
        case CRIMSON_OVERLAY_BACKEND_PRESENT: return "Present";
        case CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION: return "DirectComposition";
        default: return "Unknown";
    }
}
```

#### C API

```c
static const char* OverlayBackendLabel(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, get_overlay_backend)) return "Unavailable";
    switch (api->get_overlay_backend()) {
        case CRIMSON_OVERLAY_BACKEND_PRESENT: return "Present";
        case CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION: return "DirectComposition";
        default: return "Unknown";
    }
}
```

<!-- sdk-tabs:end -->

## Registering a layer

Use set_draw_layer with the mod ID, a stable layer ID and a CrimsonDrawLayer. Set struct_size to sizeof(CrimsonDrawLayer). The layer member contains the display name, callback, user data, order and enabled state. Use CRIMSON_OVERLAY_CONTENT for a new layer that preserves player preferences. Combine CRIMSON_OVERLAY_CONTENT, CRIMSON_OVERLAY_ORDER and CRIMSON_OVERLAY_ENABLED to set order and visibility explicitly. Set CRIMSON_OVERLAY_ENABLED or CRIMSON_OVERLAY_ORDER alone to update one property. Pass a null descriptor to remove a layer. If the layer needs the game frame as a backdrop, request CRIMSON_OVERLAY_GAME_FRAME and check the registration result.

One content layer may provide either callback or both. Set layer.on_render for drawing commands, present for native Present work, or both when the native callback captures same-frame scene data that the command callback then uses. A content request with neither callback is rejected. A property-only request must leave present and lifetime empty. Both callbacks receive layer.user_data and share the layer's callback lifetime.

On eligible UI frames, present runs before on_render. Frame generation can produce multiple displayed frames from one UI update. Avoid using callback counts to measure display FPS.

Check get_overlay_backend before requiring native rendering. The present callback borrows the application swap chain and a direct queue for the duration of the callback. When before_resize is set, release back buffer references even for a disabled layer. The queue can be null during that notification. Restore graphics state before returning. Drain GPU work and release owned resources before unloading.

| CrimsonOverlayLayer field | Meaning |
| --- | --- |
| fields | Bitmask specifying the fields supplied by this request |
| display_name | Label shown in overlay settings; a null pointer uses layer_id |
| on_render | CrimsonModOverlayRenderFn callback |
| user_data | Persistent callback state |
| z_order | Signed drawing order |
| enabled | Positive to draw, zero to disable |

| Field mask constant | Value | Fields changed |
| --- | --- | --- |
| CRIMSON_OVERLAY_CONTENT | 1 | display_name, on_render, user_data |
| CRIMSON_OVERLAY_ORDER | 2 | z_order |
| CRIMSON_OVERLAY_ENABLED | 4 | enabled |
| CRIMSON_OVERLAY_GAME_FRAME | 8 | Declares that a command layer needs the game frame. Requires a Present backend with backdrop support |
| CRIMSON_OVERLAY_PRE_FG | 16 | Accepted alongside CRIMSON_OVERLAY_CONTENT for compatibility; no separate effect under UI Hook |
| CRIMSON_OVERLAY_ALL | 7 | Content, order and enabled state |

When the backend cannot provide the game frame, registration returns 0 before retaining the callback lifetime. A successful declaration records the requirement. The mod can use layer backdrop filters or sample the read-only @background surface on a supported command batch.

CrimsonDrawLayer adds struct_size, the native present callback and an optional CrimsonCallbackLifetime to the same descriptor, so one registration call can configure command drawing, native Present work, or both on one content layer. The samples below register borrowed user_data, which the mod keeps alive itself. [Lifetime](#lifetime) shows the owned form that hands the state to a retain and release pair.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Register a HUD layer from crimson::App, then toggle or remove it at runtime.
void SetupHudOverlay(crimson::App& app) {
    app.SetOverlay(
        "hud_clock",
        "Session HUD",
        [&app](const CrimsonOverlayRenderContext& ctx) {
            if (ctx.menu_open) return;
            crimson::DrawList draw;
            draw.Rect({36, 36}, {296, 78}, {{20, 20, 20, 190}}, 4);
            draw.Text({48, 40}, {284, 74}, "HUD Active");
            app.Client().Submit(draw);
        },
        10,
        true);

    // Toggle visibility later, or remove the layer before shutdown.
    app.SetOverlayEnabled("hud_clock", true);
    app.RemoveOverlay("hud_clock");
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// The 1.1.0 layout: crimson::Mod owns registration and the CrimsonOverlayLayer descriptor.
static void RenderLegacyHud(const CrimsonOverlayRenderContext* ctx, void* user) {
    auto* client = static_cast<crimson::Client*>(user);
    if (ctx && client) {
        // Existing 1.1.0 source may pass ctx->d2d1_render_target to the retired drawing call.
        // That field is always null and the retired table slot is an empty stub that returns failure.
        // Rebuild after replacing the call with a command submission.
        client->Text("HUD Active", 36.0f, 36.0f, 260.0f, 40.0f);
    }
}

void RegisterLegacyOverlay(crimson::Mod& mod, crimson::Client& client, bool enabled) {
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER | CRIMSON_OVERLAY_ENABLED;
    layer.display_name = "Session HUD";
    layer.on_render = &RenderLegacyHud;
    layer.user_data = &client;
    layer.z_order = 10;
    layer.enabled = enabled ? 1 : 0;
    mod.SetOverlay("hud_clock", &layer);
}
```

#### C API

```c
static void RenderHudC(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user_data;
    const CrimsonColorRGBA panel = {20, 20, 20, 190};
    CrimsonDrawCommand commands[2] = {0};
    (void)layer_id;
    if (!ctx || !api || ctx->menu_open) return;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 36.0f;
    commands[0].top = 36.0f;
    commands[0].right = 296.0f;
    commands[0].bottom = 78.0f;
    commands[0].radius = 4.0f;
    commands[0].color = panel;
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 48.0f;
    commands[1].top = 40.0f;
    commands[1].right = 284.0f;
    commands[1].bottom = 74.0f;
    commands[1].utf8 = "HUD Active";
    api->submit_draw_commands(commands, 2);
}

int SetupHudOverlayC(const CrimsonModMenuApiV1* api, const char* mod_id) {
    CrimsonDrawLayer config = {0};
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer) || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    config.struct_size = sizeof(CrimsonDrawLayer);
    config.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER | CRIMSON_OVERLAY_ENABLED;
    config.layer.display_name = "Session HUD";
    config.layer.on_render = RenderHudC;
    config.layer.user_data = (void*)api;
    config.layer.z_order = 10;
    config.layer.enabled = 1;
    return api->set_draw_layer(mod_id, "hud_clock", &config);
}
```

<!-- sdk-tabs:end -->

The legacy registration wrapper remains available, but direct drawing functions and legacy target pointers are empty compatibility stubs on current hosts. Update drawing calls to submit_draw_commands or the current DrawList API. Existing binaries continue loading, while calls to retired drawing slots fail and report a clear error once.

## Command example

This example owns one client, registers the mod and installs one command layer. Start or connect before installing the layer, and load saved configuration outside drawing callbacks. Remove the layer before unregistering the mod, then release the client after every callback has returned. The C tier registers with register_mod first; that call is the same in every tier and is documented under [Registration](Registration.md).

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// crimson::App owns the client, the registration and the layer. Start first, remove before Stop.
static crimson::App app("example.demo", "Demo", "1.0.0", "Example Author");

static void DrawDemo(const CrimsonOverlayRenderContext& ctx) {
    if (ctx.menu_open) return;
    crimson::DrawList draw;
    draw.Rect({28, 28}, {350, 76}, {{24, 24, 24, 210}}, 4);
    draw.Text({40, 32}, {330, 68}, "Demo active");
    app.Client().Submit(draw);
}

bool InstallDemo() {
    if (!app.Start()) return false;
    return app.SetOverlay("status", "Demo", &DrawDemo, 10, true);
}

bool RemoveDemo() {
    const bool removed = app.RemoveOverlay("status");
    app.Stop();
    return removed;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// A 1.1.0 integration registers through crimson::Mod and owns the layer descriptor.
static crimson::Client client;
static crimson::Mod mod(client, "example.demo");

static void DrawDemo(const CrimsonOverlayRenderContext* ctx, void* user) {
    auto* owner = static_cast<crimson::Client*>(user);
    CrimsonDrawCommand panel = {};
    if (!ctx || !owner || ctx->menu_open) return;
    panel.kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    panel.left = 28.0f;
    panel.top = 28.0f;
    panel.right = 350.0f;
    panel.bottom = 76.0f;
    panel.radius = 4.0f;
    panel.color = CrimsonColorRGBA{24, 24, 24, 210};
    if (!owner->Submit(&panel, 1)) return;
    owner->Text("Demo active", 40.0f, 32.0f, 290.0f, 36.0f);
}

bool InstallDemo() {
    CrimsonOverlayLayer layer = {};
    layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    layer.display_name = "Demo";
    layer.on_render = &DrawDemo;
    layer.user_data = &client;
    layer.z_order = 10;
    if (!client.Connect()) return false;
    if (!mod.Register()) return false;
    return mod.SetOverlay("status", &layer);
}

bool RemoveDemo() {
    const bool removed = mod.SetOverlay("status", nullptr);
    mod.Unregister();
    return removed;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

static void DrawDemo(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user_data;
    const CrimsonColorRGBA panel = {24, 24, 24, 210};
    CrimsonDrawCommand commands[2] = {0};
    (void)layer_id;
    if (!ctx || !api || ctx->menu_open) return;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 28.0f;
    commands[0].top = 28.0f;
    commands[0].right = 350.0f;
    commands[0].bottom = 76.0f;
    commands[0].radius = 4.0f;
    commands[0].color = panel;
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 40.0f;
    commands[1].top = 32.0f;
    commands[1].right = 330.0f;
    commands[1].bottom = 68.0f;
    commands[1].utf8 = "Demo active";
    api->submit_draw_commands(commands, 2);
}

int InstallDemo(CrimsonModMenuApiV1* api, const char* mod_id) {
    CrimsonDrawLayer config = {0};
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    config.struct_size = sizeof(CrimsonDrawLayer);
    config.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    config.layer.display_name = "Demo";
    config.layer.on_render = DrawDemo;
    config.layer.user_data = api;
    config.layer.z_order = 10;
    return api->set_draw_layer(mod_id, "status", &config);
}

int RemoveDemo(const CrimsonModMenuApiV1* api, const char* mod_id) {
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    return api->set_draw_layer(mod_id, "status", NULL);
}
```

<!-- sdk-tabs:end -->

## Submitting commands

Call submit_draw_commands or Client::Submit inside a command layer, custom page or custom row draw callback. Pass an array of 1 to CRIMSON_DRAW_MAX_COMMANDS (32768) zero initialized CrimsonDrawCommand entries. Use the drawing command layout for the target host. An oversized batch is rejected as a whole; do not split state scopes across batches. The host consumes commands synchronously in order. The GPU batch applies Normal, Multiply, Screen, Add, DstOut, DstIn and SrcIn blend modes from CrimsonDrawPaint. It also applies axis, radial and conic two stop gradients with clamp, repeat and mirror tiling. C and C++ support indexed GPU meshes with per vertex color and UV interpolation. The Surface route supports clip, affine transform, per primitive opacity, and bounded layers with clip and per primitive opacity. Keep all referenced text, parameters and pixels valid until return. A rejected batch returns 0. A rendering failure may occur after earlier commands drew.

| Kind | Inputs |
| --- | --- |
| CRIMSON_DRAW_TEXT_UTF8, CRIMSON_DRAW_TEXT_WIDE | utf8 or wide and optional text_style |
| CRIMSON_DRAW_LINE | left and top through right and bottom, color and stroke_width |
| CRIMSON_DRAW_RECT, CRIMSON_DRAW_FILL_RECT | Bounding box and color |
| CRIMSON_DRAW_ROUNDED_RECT, CRIMSON_DRAW_FILL_ROUNDED_RECT | Bounding box, color and corner radius |
| CRIMSON_DRAW_ELLIPSE, CRIMSON_DRAW_FILL_ELLIPSE | Bounding box and color. A square makes a circle |
| CRIMSON_DRAW_BGRA | Bounding box, pixels, pixel_width, pixel_height, stride and byte_count |
| CRIMSON_DRAW_MESH | Indexed mesh vertices with position, straight RGBA color and normalized UV, plus a BGRA8 texture |
| CRIMSON_DRAW_FILL_RECT_GRADIENT | Bounding box, color as the first stop, color_secondary as the second stop and gradient_vertical for the axis |
| CRIMSON_DRAW_PATH_FILL, CRIMSON_DRAW_PATH_STROKE | path_points and path_point_count, with at most 1024 points for fills and 65536 points for strokes. Set color and the stroke width when outlining |
| CRIMSON_DRAW_STATE_CLIP, CRIMSON_DRAW_STATE_TRANSFORM, CRIMSON_DRAW_STATE_OPACITY | Clip bounds, six affine values or the opacity in state[0], respectively |
| CRIMSON_DRAW_STATE_POP | Close the innermost state |
| CRIMSON_DRAW_EDITOR | Bounds, editor handle and optional editor_style |
| CRIMSON_DRAW_LAYER_BEGIN, CRIMSON_DRAW_LAYER_END | Bracket a bounded layer with group opacity and optional filters |
| CRIMSON_DRAW_OFFSCREEN_BEGIN, CRIMSON_DRAW_OFFSCREEN_END, CRIMSON_DRAW_SURFACE_REGION | Record into or sample a named surface within a GPU command batch |

A positive stroke_width selects the outline thickness. Zero selects one unit. Images use premultiplied BGRA8 with at least four bytes per pixel and byte_count covering stride times pixel_height. Use physical pixels in overlays and virtual menu coordinates in custom menu content.

GPU command batches support meshes, named offscreen surfaces, and filtered layers. Game-frame sampling requires Present support. See [Drawing operations](Drawing-API.md#runtime-refusals) for unsupported combinations and fallbacks.

CRIMSON_DRAW_FILL_RECT_GRADIENT fills the bounding box with a two stop linear gradient, so fades and gradient fills need no Direct2D brush. It reads the two trailing command fields: color is the first stop, color_secondary the second stop, and gradient_vertical interpolates top to bottom when it is nonzero and left to right when it is zero. Leave both fields zero for every other kind. The value was appended after CRIMSON_DRAW_BGRA and no existing value was renumbered, so other commands keep their exact behaviour. Ship a compatible host and SDK. Return zero can be handled by submitting a solid fill from the callback.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Build the batch with crimson::DrawList and submit it from a command layer callback.
bool SubmitFade(crimson::App& app) {
    crimson::DrawList batch;
    batch.Gradient({36, 200}, {296, 232}, {249, 213, 152, 160}, {249, 213, 152, 0});
    batch.Text({40, 204}, {292, 228}, "Saved");
    return app.Client().Submit(batch);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// The 1.1.0 form fills CrimsonDrawCommand entries and hands them to Client::Submit.
bool SubmitFade(crimson::Client& client) {
    CrimsonDrawCommand commands[2] = {};
    commands[0].kind = CRIMSON_DRAW_FILL_RECT_GRADIENT;
    commands[0].left = 36.0f;
    commands[0].top = 200.0f;
    commands[0].right = 296.0f;
    commands[0].bottom = 232.0f;
    commands[0].color = CrimsonColorRGBA{249, 213, 152, 160};
    commands[0].color_secondary = CrimsonColorRGBA{249, 213, 152, 0};
    commands[0].gradient_vertical = 1.0f;
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 40.0f;
    commands[1].top = 204.0f;
    commands[1].right = 292.0f;
    commands[1].bottom = 228.0f;
    commands[1].utf8 = "Saved";
    return client.Submit(commands, 2);
}
```

#### C API

```c
int SubmitFade(const CrimsonModMenuApiV1* api) {
    CrimsonDrawCommand commands[2] = {0};
    const CrimsonColorRGBA gold = {249, 213, 152, 160};
    const CrimsonColorRGBA clear = {249, 213, 152, 0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_FILL_RECT_GRADIENT;
    commands[0].left = 36.0f;
    commands[0].top = 200.0f;
    commands[0].right = 296.0f;
    commands[0].bottom = 232.0f;
    commands[0].color = gold;
    commands[0].color_secondary = clear;
    commands[0].gradient_vertical = 1.0f;   /* zero fades left to right */
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 40.0f;
    commands[1].top = 204.0f;
    commands[1].right = 292.0f;
    commands[1].bottom = 228.0f;
    commands[1].utf8 = "Saved";
    if (api->submit_draw_commands(commands, 2)) return 1;
    commands[0].kind = CRIMSON_DRAW_FILL_RECT;   /* older host */
    return api->submit_draw_commands(commands, 2);
}
```

<!-- sdk-tabs:end -->

## C++ drawing batches

Include crimson_mod_menu.hpp for crimson::DrawList. Rect accepts a corner radius. A Paint with a positive stroke draws an outline. Ellipse takes a center and two radii. Line and Polyline accept the same Paint. Text selects the narrow or wide overload. Image accepts a Surface. Gradient takes two corners, the first and second stop and an optional vertical flag that defaults to true. Client::Submit accepts a DrawList, submits commands in order and clears the list after submission. Keep borrowed inputs alive until the call returns. Clear the list before reusing it after a missing capability. The C API has no batch type, so the C tier fills CrimsonDrawCommand entries itself.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// DrawList records every shape; App::Client() submits the batch from a layer callback.
bool DrawPanel(crimson::App& app) {
    crimson::DrawList batch;
    batch.Rect({16, 16}, {280, 100}, {{20, 20, 20, 200}}, 4);
    batch.Text({24, 20}, {260, 52}, "Frame rate");
    const crimson::Point points[]{{24, 80}, {80, 62}, {120, 72}, {252, 58}};
    batch.Polyline(points, 4, {{255, 255, 255, 255}, 1});
    return app.Client().Submit(batch);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// A 1.1.0 layer fills the same shapes as commands and submits them through Client::Submit.
static crimson::Client client;
static crimson::Mod mod(client, "example.panel");

static void DrawPanel(const CrimsonOverlayRenderContext* ctx, void* user) {
    auto* owner = static_cast<crimson::Client*>(user);
    const CrimsonColorRGBA panel = {20, 20, 20, 200};
    const CrimsonColorRGBA line = {255, 255, 255, 255};
    CrimsonDrawCommand commands[5] = {};
    if (!ctx || !owner || ctx->menu_open) return;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 16.0f;
    commands[0].top = 16.0f;
    commands[0].right = 280.0f;
    commands[0].bottom = 100.0f;
    commands[0].radius = 4.0f;
    commands[0].color = panel;
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 24.0f;
    commands[1].top = 20.0f;
    commands[1].right = 260.0f;
    commands[1].bottom = 52.0f;
    commands[1].utf8 = "Frame rate";
    for (int i = 0; i < 3; ++i) {
        commands[2 + i].kind = CRIMSON_DRAW_LINE;
        commands[2 + i].color = line;
        commands[2 + i].stroke_width = 1.0f;
    }
    commands[2].left = 24.0f;  commands[2].top = 80.0f;
    commands[2].right = 80.0f; commands[2].bottom = 62.0f;
    commands[3].left = 80.0f;  commands[3].top = 62.0f;
    commands[3].right = 120.0f; commands[3].bottom = 72.0f;
    commands[4].left = 120.0f; commands[4].top = 72.0f;
    commands[4].right = 252.0f; commands[4].bottom = 58.0f;
    owner->Submit(commands, 5);
}

bool InstallPanel() {
    CrimsonOverlayLayer layer = {};
    layer.fields = CRIMSON_OVERLAY_CONTENT;
    layer.display_name = "Frame rate";
    layer.on_render = &DrawPanel;
    layer.user_data = &client;
    if (!client.Connect()) return false;
    if (!mod.Register()) return false;
    return mod.SetOverlay("panel", &layer);
}

bool RemovePanel() {
    const bool removed = mod.SetOverlay("panel", nullptr);
    mod.Unregister();
    return removed;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

/* The polyline points are turned into one line command per segment. */
int SubmitPanel(const CrimsonModMenuApiV1* api) {
    static const float points[4][2] = {{24.0f, 80.0f}, {80.0f, 62.0f}, {120.0f, 72.0f}, {252.0f, 58.0f}};
    const CrimsonColorRGBA panel = {20, 20, 20, 200};
    const CrimsonColorRGBA line = {255, 255, 255, 255};
    CrimsonDrawCommand commands[5] = {0};
    int i;
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 16.0f;
    commands[0].top = 16.0f;
    commands[0].right = 280.0f;
    commands[0].bottom = 100.0f;
    commands[0].radius = 4.0f;
    commands[0].color = panel;
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 24.0f;
    commands[1].top = 20.0f;
    commands[1].right = 260.0f;
    commands[1].bottom = 52.0f;
    commands[1].utf8 = "Frame rate";
    for (i = 0; i < 3; ++i) {
        commands[2 + i].kind = CRIMSON_DRAW_LINE;
        commands[2 + i].color = line;
        commands[2 + i].stroke_width = 1.0f;
        commands[2 + i].left = points[i][0];
        commands[2 + i].top = points[i][1];
        commands[2 + i].right = points[i + 1][0];
        commands[2 + i].bottom = points[i + 1][1];
    }
    return api->submit_draw_commands(commands, 5);
}
```

<!-- sdk-tabs:end -->

## Curves and textured meshes

DrawList::Arc accepts a center, radius, start and end angles in radians, Paint and a segment count. For connected paths, use DrawList::Path(start), then LineTo, ArcTo and BezierTo. MoveTo starts a new contour and replaces the pending contour. Close connects the final point to the start. Fill and Stroke emit the accumulated points. Positive angles turn clockwise with screen Y increasing downwards. DrawList::Bezier takes three points for a quadratic curve or four for a cubic curve, followed by Paint and an optional segment count. DrawList::Curve accepts a callable that maps a parameter from 0 to 1 to a Point. Each segment adds one line command. The default is 24 segments. Counts are clamped to 1 through 4096.

Surface::Mesh draws indexed triangles into an owned image. Each Vertex supplies a pixel position, RGBA tint and normalized texture coordinates. The optional texture uses nearest sampling with coordinates clamped to its edges. The default blend is SrcOver. Vertices and indices are consumed before return. Either winding is accepted. Degenerate triangles have no effect. Invalid indices, incomplete triangles and nonfinite positions or texture coordinates return false before drawing.

DrawList::Mesh prepares indexed triangles for the GPU command batch, but the current host refuses the mesh command, so the submission returns zero. Each vertex supplies a position, straight RGBA color and normalized UV. The supplied texture uses premultiplied BGRA8 and is sampled with linear filtering. The draw list copies vertex and index arrays; keep the image pixels alive until Flush returns. Empty textures, out of range indices and nonfinite geometry are rejected.

The tier samples mirror an image. Prepare the result when the source changes, keep it alive while submitting Image and release it after the final callback. Check the return value before using the result. A curve is a run of line commands, so a tier without the DrawList helper emits those lines itself and a tier without a mesh helper submits the pixels it prepared.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// Arc, Bezier and Curve expand into line commands; Mesh rasterizes triangles into owned pixels.
bool DrawCurve(crimson::App& app) {
    crimson::DrawList batch;
    batch.Arc({120, 60}, 40, 0.0f, 3.14159265f, {{255, 210, 120, 255}, 2});
    batch.Bezier({20, 120}, {60, 60}, {140, 60}, {180, 120}, {{120, 210, 255, 255}, 2});
    return app.Client().Submit(batch);
}

bool BuildMirror(crimson::Surface& result, const crimson::Surface& source) {
    const float w = float(result.Width());
    const float h = float(result.Height());
    const CrimsonColorRGBA white{255, 255, 255, 255};
    const crimson::Vertex vertices[]{
        {{0, 0}, white, {1, 0}}, {{w, 0}, white, {0, 0}},
        {{w, h}, white, {0, 1}}, {{0, h}, white, {1, 1}}
    };
    const uint32_t indices[]{0, 1, 2, 0, 2, 3};
    return result.Mesh(vertices, 4, indices, 6, &source, crimson::Blend::Src);
}

bool DrawMirror(crimson::App& app, const crimson::Surface& mirrored) {
    const auto command = mirrored.Image(24, 24, float(mirrored.Width()), float(mirrored.Height()));
    return app.Client().Submit(&command, 1);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>
#include <cmath>
#include <cstring>
#include <vector>

// A 1.1.0 layer emits the arc as line commands and submits the mirrored rows it prepared.
static crimson::Client client;
static crimson::Mod mod(client, "example.curve");
static std::vector<uint8_t> g_mirrored;

static void DrawArc(const CrimsonOverlayRenderContext* ctx, void* user) {
    auto* owner = static_cast<crimson::Client*>(user);
    const CrimsonColorRGBA paint = {255, 210, 120, 255};
    CrimsonDrawCommand segments[24] = {};
    const int count = 24;
    if (!ctx || !owner || ctx->menu_open) return;
    for (int i = 0; i < count; ++i) {
        const float a0 = 3.14159265f * float(i) / float(count);
        const float a1 = 3.14159265f * float(i + 1) / float(count);
        segments[i].kind = CRIMSON_DRAW_LINE;
        segments[i].color = paint;
        segments[i].stroke_width = 2.0f;
        segments[i].left = 120.0f + 40.0f * std::cos(a0);
        segments[i].top = 60.0f + 40.0f * std::sin(a0);
        segments[i].right = 120.0f + 40.0f * std::cos(a1);
        segments[i].bottom = 60.0f + 40.0f * std::sin(a1);
    }
    owner->Submit(segments, count);
}

static bool BuildMirror(const uint8_t* source, int width, int height, int stride) {
    if (!source || width <= 0 || height <= 0 || stride < width * 4) return false;
    g_mirrored.resize(size_t(width) * size_t(height) * 4);
    for (int y = 0; y < height; ++y) {
        const uint8_t* row = source + size_t(y) * size_t(stride);
        uint8_t* out = g_mirrored.data() + size_t(y) * size_t(width) * 4;
        for (int x = 0; x < width; ++x) {
            std::memcpy(out + size_t(x) * 4, row + size_t(width - 1 - x) * 4, 4);
        }
    }
    return true;
}

static bool SubmitMirror(crimson::Client& owner, int width, int height) {
    CrimsonDrawCommand image = {};
    if (g_mirrored.empty()) return false;
    image.kind = CRIMSON_DRAW_BGRA;
    image.left = 24.0f;
    image.top = 24.0f;
    image.right = 24.0f + float(width);
    image.bottom = 24.0f + float(height);
    image.pixels = g_mirrored.data();
    image.pixel_width = uint32_t(width);
    image.pixel_height = uint32_t(height);
    image.stride = uint32_t(width) * 4;
    image.byte_count = uint32_t(g_mirrored.size());
    return owner.Submit(&image, 1);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"
#include <string.h>

/* C has no batch helper: the mirrored pixels are prepared once and submitted as one image command. */
static uint8_t g_mirror[160 * 48 * 4];

static int BuildMirror(const uint8_t* source, int width, int height, int stride) {
    int x;
    int y;
    if (!source || width <= 0 || height <= 0 || stride < width * 4) return 0;
    if ((size_t)width * (size_t)height * 4 > sizeof(g_mirror)) return 0;
    for (y = 0; y < height; ++y) {
        const uint8_t* row = source + (size_t)y * (size_t)stride;
        uint8_t* out = g_mirror + (size_t)y * (size_t)width * 4;
        for (x = 0; x < width; ++x) {
            memcpy(out + (size_t)x * 4, row + (size_t)(width - 1 - x) * 4, 4);
        }
    }
    return 1;
}

int SubmitMirror(const CrimsonModMenuApiV1* api, int width, int height) {
    CrimsonDrawCommand image = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    if (width <= 0 || height <= 0) return 0;
    image.kind = CRIMSON_DRAW_BGRA;
    image.left = 24.0f;
    image.top = 24.0f;
    image.right = 24.0f + (float)width;
    image.bottom = 24.0f + (float)height;
    image.pixels = g_mirror;
    image.pixel_width = (uint32_t)width;
    image.pixel_height = (uint32_t)height;
    image.stride = (uint32_t)width * 4;
    image.byte_count = (uint32_t)((size_t)width * (size_t)height * 4);
    return api->submit_draw_commands(&image, 1);
}
```

<!-- sdk-tabs:end -->

Every example shares the same CrimsonModMenuApiV1 function table, API version 1 and registration ABI version 1. Keep callback state alive until removal completes and never block waiting for removal inside the render callback.

## Drawing scopes and fallbacks

Use a C++ scope for Clip, Transform, Opacity or Layer. End the scope before submitting the list. In C, balance each pushed state with STATE_POP and bracket layers with LAYER_BEGIN and LAYER_END. Complete every scope within the callback. A custom row remains clipped to its row and a custom page uses the bounds supplied by its callback.

A layer specifies bounds and group opacity. GPU command batches can apply blur, shadow, color matrix, tint and noise. See [Drawing operations](Drawing-API.md#8-layer-with-filters) for filter limits and fallback behavior.

Game-frame sampling is not available yet. Both a registration that declares CRIMSON_OVERLAY_GAME_FRAME and a draw command that sets include_game_frame return failure on every backend. Prepare a fallback instead of relying on a backdrop effect. With several mods enabled, drawing follows the order shown under overlay settings. Player changes can move or disable layers. A callback draws at its assigned position.

## Reusable images and effects

Include crimson_mod_menu.hpp for crimson::Surface. This C++ helper owns a CPU image with up to 16,777,216 pixels. Prepare reusable images outside the frame loop. Image returns a borrowed command. Data provides access to the premultiplied BGRA bytes. Avoid changing or destroying a surface during submission. Surface filters run when the mod calls them. Prepare or refresh that content when inputs change to keep work out of the frame loop.

GradientRect supports Linear, Radial and Conic with two color stops. Pattern supports Clamp, Repeat and Mirror. Layer composites another surface using Porter Duff modes, Multiply, Screen or Add. GaussianBlur accepts a standard deviation from 0 to 64 pixels. BackdropBlur samples a rectangle of a supplied background surface behind the foreground. It cannot capture the game frame. DropShadow uses the image alpha and clips at the surface edges. ColorMatrix accepts a row major matrix of 5 rows by 4 columns on straight RGBA channels in the range 0 to 1, where the first four rows hold each output channel's coefficients over the R, G, B and A inputs and the last row is an additive offset. The filters belong to the C++ surface helper, so the C tier submits the premultiplied bytes the mod prepared.

These Surface helpers operate on CPU owned images. They do not enable CrimsonDrawLayer filter execution, GPU render-to-texture reuse or game-frame sampling. The compact performance overlay uses the same DrawList command API in both display paths. The full menu path includes the HUD once in the frame batch. When the menu and other overlay work are idle, the HUD only optimization skips the full menu callback and submits the HUD once through its lightweight GPU path.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// Prepare the badge once, submit the borrowed command from a layer callback, then release it.
crimson::Surface MakeBadge() {
    crimson::Surface badge(160, 48);
    badge.GradientRect(crimson::Gradient::Linear, {255, 210, 120, 255},
                       {140, 80, 20, 255}, 0, 0, 160, 0, 8, 2);
    badge.DropShadow(0, 2, 1.5f, {0, 0, 0, 150});
    return badge;
}

bool DrawBadge(crimson::App& app, const crimson::Surface& badge) {
    crimson::DrawList batch;
    batch.Image({16, 24}, {176, 72}, badge);
    return app.Client().Submit(batch);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// A 1.1.0 layer keeps its own premultiplied pixels and one reusable image command.
static crimson::Client client;
static crimson::Mod mod(client, "example.badge");
static std::vector<uint8_t> g_badge;

static void BuildBadge() {
    g_badge.assign(size_t(160) * 48 * 4, 0);
    for (int y = 0; y < 48; ++y) {
        uint8_t* row = g_badge.data() + size_t(y) * 160 * 4;
        for (int x = 0; x < 160; ++x) {
            const float t = float(x) / 159.0f;
            row[size_t(x) * 4 + 0] = uint8_t(120.0f - 100.0f * t);   /* B */
            row[size_t(x) * 4 + 1] = uint8_t(210.0f - 130.0f * t);   /* G */
            row[size_t(x) * 4 + 2] = uint8_t(255.0f - 115.0f * t);   /* R */
            row[size_t(x) * 4 + 3] = 255;                            /* A */
        }
    }
}

static void DrawBadge(const CrimsonOverlayRenderContext* ctx, void* user) {
    auto* owner = static_cast<crimson::Client*>(user);
    CrimsonDrawCommand image = {};
    if (!ctx || !owner || ctx->menu_open || g_badge.empty()) return;
    image.kind = CRIMSON_DRAW_BGRA;
    image.left = 16.0f;
    image.top = 24.0f;
    image.right = 176.0f;
    image.bottom = 72.0f;
    image.pixels = g_badge.data();
    image.pixel_width = 160;
    image.pixel_height = 48;
    image.stride = 160 * 4;
    image.byte_count = uint32_t(g_badge.size());
    owner->Submit(&image, 1);
}

bool InstallBadge() {
    CrimsonOverlayLayer layer = {};
    layer.fields = CRIMSON_OVERLAY_CONTENT;
    layer.display_name = "Badge";
    layer.on_render = &DrawBadge;
    layer.user_data = &client;
    BuildBadge();
    if (!client.Connect()) return false;
    if (!mod.Register()) return false;
    return mod.SetOverlay("badge", &layer);
}

bool RemoveBadge() {
    const bool removed = mod.SetOverlay("badge", nullptr);
    mod.Unregister();
    g_badge.clear();
    return removed;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

/* The filters live in the C++ surface helper, so a C integration submits prepared BGRA8 bytes. */
static uint8_t g_badge[160 * 48 * 4];

static void BuildBadge(void) {
    int x;
    int y;
    for (y = 0; y < 48; ++y) {
        uint8_t* row = g_badge + (size_t)y * 160 * 4;
        for (x = 0; x < 160; ++x) {
            const float t = (float)x / 159.0f;
            row[(size_t)x * 4 + 0] = (uint8_t)(120.0f - 100.0f * t);
            row[(size_t)x * 4 + 1] = (uint8_t)(210.0f - 130.0f * t);
            row[(size_t)x * 4 + 2] = (uint8_t)(255.0f - 115.0f * t);
            row[(size_t)x * 4 + 3] = 255;
        }
    }
}

int SubmitBadge(const CrimsonModMenuApiV1* api) {
    CrimsonDrawCommand image = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    image.kind = CRIMSON_DRAW_BGRA;
    image.left = 16.0f;
    image.top = 24.0f;
    image.right = 176.0f;
    image.bottom = 72.0f;
    image.pixels = g_badge;
    image.pixel_width = 160;
    image.pixel_height = 48;
    image.stride = 160 * 4;
    image.byte_count = sizeof(g_badge);
    return api->submit_draw_commands(&image, 1);
}
```

<!-- sdk-tabs:end -->

## Render callback

CrimsonModOverlayRenderFn receives layer_id, ctx, and user_data. Draw during this callback and keep expensive work prepared ahead of rendering. A command layer submits commands and reads no graphics pointers; a native layer receives the swap chain in CrimsonPresentFrame.

| CrimsonOverlayRenderContext field | Meaning |
| --- | --- |
| d2d1_render_target | Reserved legacy field. Always null on 1.8.0 |
| dwrite_factory | Reserved legacy field. Always null on 1.8.0 |
| width, height | Screen dimensions in pixels |
| menu_open | 1 while the settings menu is open |
| hdr_mode | 0 for SDR, 1 for scRGB, 2 for HDR10 PQ |
| paper_white_nits | Reference white luminance for HDR presentation |
| font_collection | Reserved legacy field. Always null on 1.8.0 |
| font_family_name | Recommended game font family for the current language |

Overlay dimensions use screen pixels, whereas custom menu pages use virtual coordinates documented in [Pages](Pages.md). Use [commands](#submitting-commands) to draw, and get_font_info for copied font metadata.

## Querying layer state

overlay_state accepts mod_id and layer_id and returns 0 for an absent layer, 1 for a disabled layer, or 2 for an enabled layer. Players can toggle layer visibility and order directly from the host overlay settings, so polling overlay_state lets worker loops skip preparation while disabled. A disabled mod suspends rendering independently of the stored layer preference. The command overlay context supplies width, height, menu_open, hdr_mode, paper_white_nits and the host font family name when available. Legacy native rendering pointers are reserved and return null in command overlays. Use get_font_info for copied font metadata.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Skip expensive HUD work while the player has disabled the layer in overlay settings.
bool ShouldPrepareHud(crimson::App& app) {
    return app.Client().OverlayState("com.example.hud", "hud_clock") == 2;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
bool ShouldPrepareHudLegacy(crimson::Client& client) {
    return client.OverlayState("com.example.hud", "hud_clock") == 2;
}
```

#### C API

```c
int ShouldPrepareHudC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, overlay_state)) return 0;
    return api->overlay_state("com.example.hud", "hud_clock") == 2;
}
```

<!-- sdk-tabs:end -->

## Lifetime

Keep the render callback and user_data alive while the layer is registered and during an active draw. In the Latest C++ SDK, App::Stop drains active callbacks and unregisters owned layers cleanly, so a captured shared_ptr survives until the app stops. With the Legacy C++ SDK or C API, remove the layer and finish active callbacks before releasing state.

Set lifetime to a CrimsonCallbackLifetime with thread safe retain and release functions when layer.user_data needs shared ownership. The host keeps one reference through the final snapshot. Keep your own reference through registration. Without lifetime, keep data alive through removal and every outstanding callback. Never wait for removal inside a draw callback.

set_draw_layer accepts the descriptor together with that lifetime. The host takes one reference before accepting the layer and returns it after the last frame snapshot or queued callback that still refers to the state has finished, so replacement, removal and shutdown never leave a draw reading freed memory. Both functions must be thread safe, and the caller keeps its own reference until the call returns. The 1.1.0 layer carried the same lifetime through set_overlay_layer_owned, which is retired; pass the lifetime in CrimsonDrawLayer on current hosts.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>
#include <memory>

struct HudState {
    crimson::Client* client = nullptr;   // owned by the app and outlives every callback
    bool enabled = true;
};

// crimson::App retains its own callback state, so the captured shared_ptr lives until Stop drains it.
bool InstallOwnedHud(crimson::App& app, const std::shared_ptr<HudState>& state) {
    state->client = &app.Client();
    return app.SetOverlay("hud_clock", "HUD Clock",
        [state](const CrimsonOverlayRenderContext& ctx) {
            crimson::DrawList draw;
            if (!state->enabled || ctx.menu_open || !state->client) return;
            draw.Rect({36, 36}, {296, 78}, {{20, 20, 20, 190}}, 4);
            draw.Text({48, 40}, {284, 74}, "HUD Active");
            state->client->Submit(draw);
        }, 10, true);
}

void RemoveOwnedHud(crimson::App& app) {
    app.RemoveOverlay("hud_clock");
    app.Stop();   // drains active callbacks before the captured state is released
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>
#include <atomic>

struct HudState {
    std::atomic<int> references{1};
    crimson::Client* client = nullptr;
    bool enabled = true;
};

static void RetainHud(void* user_data) {
    static_cast<HudState*>(user_data)->references.fetch_add(1, std::memory_order_relaxed);
}

static void ReleaseHud(void* user_data) {
    auto* state = static_cast<HudState*>(user_data);
    if (state->references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete state;
}

static void RenderHud(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    auto* state = static_cast<HudState*>(user_data);
    CrimsonDrawCommand panel = {};
    if (!ctx || !state || !state->enabled || !state->client || ctx->menu_open) return;
    panel.kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    panel.left = 36.0f;
    panel.top = 36.0f;
    panel.right = 296.0f;
    panel.bottom = 78.0f;
    panel.radius = 4.0f;
    panel.color = CrimsonColorRGBA{20, 20, 20, 190};
    state->client->Submit(&panel, 1);
}

// The 1.1.0 integration hands the reference pair to the host and keeps one reference itself.
bool InstallOwnedHud(crimson::Client& client, crimson::Mod& mod, HudState* state) {
    const CrimsonCallbackLifetime lifetime{&RetainHud, &ReleaseHud};
    CrimsonDrawLayer config = {};
    if (!state || !mod.Register()) return false;
    config.struct_size = sizeof(config);
    config.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    config.layer.display_name = "HUD Clock";
    config.layer.on_render = &RenderHud;
    config.layer.user_data = state;
    config.layer.z_order = 10;
    config.lifetime = &lifetime;
    state->client = &client;   // the client outlives every callback of this layer
    RetainHud(state);   // the caller keeps its own reference until the call returns
    const bool installed = client.SetLayer("example.hud", "hud_clock", config);
    ReleaseHud(state);
    return installed;
}

bool RemoveOwnedHud(crimson::Client& client, crimson::Mod& mod) {
    const bool removed = client.RemoveLayer("example.hud", "hud_clock");
    mod.Unregister();
    return removed;
}
```

#### C API

```c
static void RetainLayerState(void* user_data) {
    LayerState* state = (LayerState*)user_data;
    atomic_fetch_add(&state->references, 1);
}

static void ReleaseLayerState(void* user_data) {
    LayerState* state = (LayerState*)user_data;
    if (atomic_fetch_sub(&state->references, 1) == 1) FreeLayerState(state);
}

int InstallOwnedHudLayer(const CrimsonModMenuApiV1* api, const char* mod_id, LayerState* state) {
    CrimsonDrawLayer config = {0};
    const CrimsonCallbackLifetime lifetime = { RetainLayerState, ReleaseLayerState };
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    config.struct_size = sizeof(CrimsonDrawLayer);
    config.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    config.layer.display_name = "HUD Clock";
    config.layer.on_render = RenderHud;
    config.layer.user_data = state;
    config.layer.z_order = 10;
    config.lifetime = &lifetime;
    return api->set_draw_layer(mod_id, "hud_clock", &config);
}
```

<!-- sdk-tabs:end -->

## Compatibility

The following deprecated operations retain callable slots for previously compiled mods. They return zero and log an error once per operation per process. The old font copy also clears valid output buffers. Rebuild drawing integrations with the current SDK. Other mod services keep their original offsets.

| Deprecated | Active replacement |
| --- | --- |
| set_overlay_layer, set_overlay_layer_owned | set_draw_layer |
| draw_text_utf8, draw_text_wide | submit_draw_commands |
| draw_text_editor | draw_editor |
| copy_game_font, game_font_revision | get_font_info |

The retired slots affect a compiled binary that calls the table directly. The headers keep the 1.1.0 spellings: crimson::Mod::SetOverlay fills a CrimsonDrawLayer for you, crimson::App::SetOverlay chooses the best slot the host offers, and the crimson::Client::DrawOverlayText and crimson::TextEditor::Draw overloads that take a render target ignore it. Each one forwards to the current operation and falls back to a retired slot only when the host offers nothing better, so a 1.1.0 source recompiles without edits. A replacement call is still the better choice for new work.

See [Text](Text.md), [Fonts](Fonts.md), [Charts](Charts.md) and [Versions](Versions.md).
