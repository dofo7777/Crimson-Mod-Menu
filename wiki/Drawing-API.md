# Drawing operations

See [drawing on a private texture](Capture-and-Streams.md#drawing-on-a-private-texture) and [preview pages and capture exclusion](Capture-and-Streams.md#preview-pages-and-capture-exclusion).

Crimson Mod Menu exposes every drawing operation through the single CrimsonModMenuApiV1 function table. This page documents the whole drawing surface once, in nine groups: layers, text with measurement and the editor handle, lines and polylines and beziers, shapes, path steps, images, state scopes, layers with filters, and font information with flush. Each group is shown in three tiers as separate fenced blocks: the latest C++ SDK, the legacy 1.1.0 C++ SDK, and the C API.

Drawing uses API version 1 and registration ABI version 1. Both stay distinct from the product version and from the release date.

All command groups share the selected output. In [UI Hook mode](Rendering.md) a native callback can update its resources before command drawing. The current display buffer can differ from the UI texture. Use drawing commands for content that needs to appear with the menu. Keep callback data valid until the host releases it. A successful command submission confirms acceptance into the current batch. Final display also depends on the game completing that frame.

Commands accumulate in a batch and reach the host when the batch is flushed inside a draw callback or inside a layer callback. A submission carries between one and 32768 commands. The host consumes the batch synchronously and in order, so text, styles, pixel buffers, path points, mesh vertices, layer descriptors and paint blocks only need to stay valid until the call returns. A refused batch returns 0 and draws nothing at all, so a failure never leaves a half drawn frame.

The outcome depends on the callback and renderer capabilities. Check the submission result and keep a fallback for optional effects.

## What each tier can do

| Operation | Latest C++ SDK | Legacy 1.1.0 C++ | C API |
| --- | --- | --- | --- |
| Register and remove a layer | App::SetOverlay, App::RemoveOverlay | Mod::SetOverlay, which forwards to set_draw_layer | set_draw_layer, null descriptor removes |
| Text | DrawList::Text, Client::Text | DrawOverlayText, which forwards to a text command | CRIMSON_DRAW_TEXT_UTF8 and CRIMSON_DRAW_TEXT_WIDE |
| Text measurement | Client::MeasureText | Not available | measure_text when the slot is present |
| Editor handle | TextEditor::Draw, DrawList::Editor, draw_editor | TextEditor::Draw with a target, which forwards to draw_editor | draw_editor, plus the retired draw_text_editor |
| Lines and polylines | Line, Polyline, StrokePath | StrokePath only | CRIMSON_DRAW_LINE, CRIMSON_DRAW_PATH_STROKE |
| Arcs, quadratic and cubic beziers | Arc, Bezier, Curve, PathBuilder::ArcTo and BezierTo | Not available | Not available, the caller flattens curves |
| Rectangles, ellipses, circles, polygons, triangles, quads | Rect, Ellipse, Circle, Polygon, Triangle, Quad | Not available | Rectangle and ellipse kinds, plus path fills for polygons |
| Path steps, MoveTo through Close | PathBuilder | Not available, point arrays only | Not available, finished vertex lists only |
| Images, crop and tint | Image overloads, RoundedImage | Not available | CRIMSON_DRAW_BGRA with a source box and tint |
| Resident images | ResidentImage, Client::CreateImage, ResidentImage::Update | Not available | create_image, update_image, CRIMSON_DRAW_IMAGE, destroy_image |
| Quad mapping | ImageQuad | Not available | CRIMSON_DRAW_MESH with indexed vertices and a texture |
| Clip, transform, opacity | Clip, ClipEllipse, ClipPath, Transform, Opacity | Not available | CRIMSON_DRAW_STATE_CLIP, CLIP_ELLIPSE, CLIP_PATH, TRANSFORM, OPACITY, POP |
| Layer filters | Layer with a filter chain | Not available | CRIMSON_DRAW_LAYER_BEGIN with filters |
| Game frame layer | GameFrameLayer | Not available | CRIMSON_OVERLAY_GAME_FRAME |
| Font information | Client::FontInfo, get_font_info | copy_game_font and game_font_revision, both retired | get_font_info |
| Batch flush | DrawList::Flush, Client::Submit | No batch existed | submit_draw_commands |

## Runtime refusals

| Request | Result |
| --- | --- |
| Game-frame backdrop or @background on an unsupported renderer | Registration or submission returns 0. Older hosts using DirectComposition cannot provide the game frame |
| Game-frame request on Present with no usable copy for a frame | The affected backdrop or sample follows its fallback. The rest of the batch can continue |
| Named offscreen commands in a direct target submission | The batch returns 0. Submit through a GPU command layer |
| Unknown surface name, opening @background for writing, or an unmatched layer or offscreen end | The batch returns 0 |
| Sampling the surface currently being drawn into | The affected sample is skipped |
| Editor widget in a GPU command layer | The batch returns 0. Use draw_editor in an interactive custom page or row |

Named offscreen scopes use CRIMSON_DRAW_OFFSCREEN_BEGIN and CRIMSON_DRAW_OFFSCREEN_END. Set paint.surface to @aux or @aux2. Set CRIMSON_PAINT_CLEAR to clear the surface on entry. Contents can persist across frames until the drawing target changes size or format. Use CRIMSON_DRAW_SURFACE_REGION to sample a surface into the destination rectangle, with optional source crop, rotation and tint. The read-only @background name samples the game-frame copy on supported Present paths. Surface sampling draws into a GPU target. The API provides no CPU pixel readback.
## Style parameters, not calls

Stroke, fill and gradient are not separate operations. They are fields of the style block that travels with a command, so the same shape command fills or outlines depending on the values, and no call exists to switch between them.

In the latest SDK the style block is the Paint aggregate: color, stroke width, blend mode, gradient mode, tiling, gradient angle, repeat scale, repeat offset, the gradient flag, the second stop and the vertical axis flag. In the C API the block is CrimsonDrawPaint, checked field by field with CRIMSON_PAINT_HAS so a shorter block stays readable.

| Style field | Effect |
| --- | --- |
| stroke width zero | Fills the shape, and for a closed polygon fill it closes the outline implicitly |
| stroke width above zero | Outlines the shape or strokes the open polyline with round caps and round joins |
| color | Solid colour, and the first gradient stop when the gradient flag is set |
| second stop and vertical flag | Two stop gradient across the bounding box, top to bottom or left to right |
| gradient mode, tiling, angle, repeat scale, repeat offset | Axis, linear, radial or conic interpolation, clamped, repeated or mirrored |
| corner radius | Rounded rectangle kinds only, clamped to half of the shorter side |
| blend mode | Premultiplied compositing mode, normal source over by default |

GPU command batches support gradient paint and blend modes. For rounded images, use a clip around the image command. The image command itself does not read a radius.

## Contents

1. [Layers](#1-layers)
2. [Text, measurement and the editor handle](#2-text-measurement-and-the-editor-handle)
3. [Lines, polylines and beziers](#3-lines-polylines-and-beziers)
4. [Shapes](#4-shapes)
5. [Path steps](#5-path-steps)
6. [Images](#6-images)
7. [State scope for clip, transform and opacity](#7-state-scope-for-clip-transform-and-opacity)
8. [Layer with filters](#8-layer-with-filters)
9. [Font info and flush](#9-font-info-and-flush)

## 1. Layers

A layer is a registered drawing surface with its own render callback. set_draw_layer takes the mod ID, a stable layer ID and a CrimsonDrawLayer descriptor: the structure size, the layer member, an optional native present callback, and an optional callback lifetime. The layer member carries a field mask, the display name, the render callback, user data, the drawing order and the enabled state.

Use CRIMSON_OVERLAY_CONTENT to register content, add CRIMSON_OVERLAY_ORDER or CRIMSON_OVERLAY_ENABLED to change one property, and pass a null descriptor to remove the layer. Register the mod first, keep the client and the user data alive while the layer exists, and remove the layer before unregistering. A command layer draws through the same command kinds as a custom row, so the drawing code in the later groups runs unchanged inside a layer callback.

The field mask values are CRIMSON_OVERLAY_CONTENT 1, CRIMSON_OVERLAY_ORDER 2, CRIMSON_OVERLAY_ENABLED 4 and CRIMSON_OVERLAY_GAME_FRAME 8. CRIMSON_OVERLAY_ALL is 7. Request game-frame access only when the layer needs it, and check the registration result. CRIMSON_OVERLAY_PRE_FG (16) is accepted alongside CRIMSON_OVERLAY_CONTENT for ABI compatibility and has no separate effect. A busy GPU can cause an overlay frame to be skipped.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// crimson::App owns the client and the registration. The client must outlive every callback.
bool InstallHudLayer(crimson::App& app) {
    crimson::Client& client = app.Client();
    if (!app.Start()) return false;
    const bool installed = app.SetOverlay("hud", "Session HUD",
        [&client](const CrimsonOverlayRenderContext& ctx) {
            if (ctx.menu_open) return;
            crimson::DrawList batch;
            batch.Rect({24, 24}, {320, 72}, {{18, 18, 18, 200}}, 6);
            batch.Text({36, 32}, {308, 64}, "HUD active");
            client.Submit(batch);
        }, 10, true);
    if (!installed) app.Stop();
    return installed;
}

bool RemoveHudLayer(crimson::App& app) {
    const bool removed = app.RemoveOverlay("hud");
    app.Stop();
    return removed;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 registration: crimson::Mod owns the descriptor and the callback draws through the client.
static void RenderHud(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    auto* client = static_cast<crimson::Client*>(user_data);
    if (!ctx || !client || ctx->menu_open) return;
    client->DrawOverlayText(nullptr, "HUD active", 36.0f, 32.0f, 272.0f, 32.0f);
}

bool InstallHudLayer(crimson::Mod& mod, crimson::Client& client) {
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    layer.display_name = "Session HUD";
    layer.on_render = &RenderHud;
    layer.user_data = &client;
    layer.z_order = 10;
    // This wrapper forwards to set_draw_layer, so a 1.1.0 source registers a layer on a current
    // host. A host that predates that slot reaches the retired set_overlay_layer, which returns
    // 0 and logs once per process, so the layer is not registered there.
    return mod.SetOverlay("hud", &layer);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

static void RenderHud(const char* layer_id, const CrimsonOverlayRenderContext* ctx,
                      void* user_data) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user_data;
    CrimsonDrawCommand commands[2] = {0};
    (void)layer_id;
    if (!ctx || !api || ctx->menu_open) return;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 24.0f;
    commands[0].top = 24.0f;
    commands[0].right = 320.0f;
    commands[0].bottom = 72.0f;
    commands[0].radius = 6.0f;
    commands[0].color = (CrimsonColorRGBA){18, 18, 18, 200};
    commands[1].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[1].left = 36.0f;
    commands[1].top = 32.0f;
    commands[1].right = 308.0f;
    commands[1].bottom = 64.0f;
    commands[1].utf8 = "HUD active";
    api->submit_draw_commands(commands, 2);
}

int InstallHudLayer(const CrimsonModMenuApiV1* api, const char* mod_id) {
    CrimsonDrawLayer config = {0};
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    config.struct_size = sizeof(CrimsonDrawLayer);
    config.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ORDER;
    config.layer.display_name = "Session HUD";
    config.layer.on_render = RenderHud;
    config.layer.user_data = (void*)api;
    config.layer.z_order = 10;
    return api->set_draw_layer(mod_id, "hud", &config);
}

int RemoveHudLayer(const CrimsonModMenuApiV1* api, const char* mod_id) {
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    return api->set_draw_layer(mod_id, "hud", NULL);
}
```

<!-- sdk-tabs:end -->

## 2. Text, measurement and the editor handle

A text command carries the string, the layout box and an optional CrimsonDrawTextParams with the font size, a colour pointer, the shadow flag, the horizontal and vertical alignment, and an optional custom family name. The style block is versioned by its first field: set struct_size to sizeof(CrimsonDrawTextParams), and the host guards every field read by it, so shorter or older blocks simply lack the tail fields. Blocks built against the original 40-byte layout (no struct_size, font_size at offset 0) are still accepted: the host probes the first word and reads them by the legacy layout, with the tail fields treated as zero. The tail fields add a bold flag (synthetic bold that leaves advances and metrics unchanged), a vector stroke: stroke_width in logical pixels (scaled to device pixels, rounded up, capped at 16) plus stroke_color draw an outline in addition to the fill when stroke_width is above zero, and a no_wrap flag: zero (the default) keeps word wrapping inside the given width, while a non-zero value disables wrapping so overflowing text stays on one clipped line — measure_text honors the same mode. Pass one of the narrow or the wide string, never both. A zero or negative font size selects the host default of 18, and the game language font stack supplies the faces unless a family name is given. The string and the style stay borrowed until the flush returns.

measure_text reports the host layout instead of an estimate: width including trailing whitespace, height, and the line count after wrapping. The caller fills struct_size, passes exactly one of the narrow or wide string, a layout box where a value at or below zero means unbounded, and an optional style. It is callable outside a draw callback, which makes it the right call for column widths and button sizing before a frame exists. A host without the slot reports 0.

The editor handle comes from create_text_editor and is drawn by draw_editor inside a draw callback. draw_editor returns a bitmask of CrimsonTextEditorResult: changed 1, committed 2, cancelled 4 and focused 8. It returns 0 when there is nothing to report, and also when no draw target is active, the handle is unknown, or the box is degenerate. The same handle can be recorded inside a batch as the CRIMSON_DRAW_EDITOR kind, with an optional style. That batch kind draws on a direct drawing target; the instance batch has no editor widget and refuses the whole batch that carries the kind. Release the handle with destroy_text_editor, and read or replace its text with get_text_editor_text and set_text_editor_text.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

// One text command in a batch: size, colour, shadow and vertical centring.
void AddLabel(crimson::DrawList& batch, const char* value) {
    CrimsonColorRGBA color{240, 232, 214, 255};
    CrimsonDrawTextParams style{};
    style.font_size = 18.0f;
    style.color = &color;
    style.shadowed = 1;
    style.paragraph_alignment = 1;
    batch.Text({24, 24}, {360, 56}, value, &style);
}

// Exact host layout, callable outside a draw callback.
bool MeasureLabel(const crimson::Client& client, const char* value, CrimsonTextMetrics& metrics) {
    return client.MeasureText(value, nullptr, 320.0f, 200.0f, &metrics);
}

// The handle comes from crimson::TextEditor and draws only inside a draw callback.
uint32_t DrawLabelEditor(crimson::TextEditor& editor, const CrimsonTextEditorStyle& style) {
    return editor.Draw(24.0f, 88.0f, 336.0f, 44.0f, &style);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 text went through the render target. On a current host this wrapper forwards to a text
// command, so the label draws; a host that lacks submit_draw_commands reaches the retired
// draw_text_utf8 slot, which returns 0 and logs once.
bool DrawLabel(crimson::Client& client, void* legacy_target, const char* value) {
    CrimsonColorRGBA color{240, 232, 214, 255};
    CrimsonDrawTextParams style{};
    style.font_size = 18.0f;
    style.color = &color;
    return client.DrawOverlayText(legacy_target, value, 24.0f, 24.0f, 336.0f, 32.0f, &style);
}

// 1.1.0 has no measurement query at all, so there is nothing to forward: a source that needed a
// width shipped its own approximation. The editor call below forwards to draw_editor on a current
// host and reaches the retired draw_text_editor stub elsewhere, which returns 0.
uint32_t DrawEditor(crimson::TextEditor& editor) {
    return editor.Draw(nullptr, 24.0f, 88.0f, 336.0f, 44.0f, nullptr);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int DrawLabelBlock(const CrimsonModMenuApiV1* api, const char* text,
                   CrimsonTextEditorHandle editor) {
    CrimsonColorRGBA color = {240, 232, 214, 255};
    CrimsonDrawTextParams style = {0};
    CrimsonTextMetrics metrics = {0};
    CrimsonDrawCommand commands[2] = {0};
    if (!api || !text) return 0;
    style.font_size = 18.0f;
    style.color = &color;
    style.shadowed = 1;
    style.paragraph_alignment = 1;
    if (CRIMSON_API_HAS(*api, measure_text)) {
        metrics.struct_size = sizeof(CrimsonTextMetrics);
        if (!api->measure_text(text, NULL, &style, 320.0f, 200.0f, &metrics)) return 0;
    }
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_TEXT_UTF8;
    commands[0].left = 24.0f;
    commands[0].top = 24.0f;
    commands[0].right = 360.0f;
    commands[0].bottom = 56.0f;
    commands[0].utf8 = text;
    commands[0].text_style = &style;
    if (editor) {
        /* Draws on a direct drawing target; the instance batch refuses this kind. */
        commands[1].kind = CRIMSON_DRAW_EDITOR;
        commands[1].left = 24.0f;
        commands[1].top = 88.0f;
        commands[1].right = 360.0f;
        commands[1].bottom = 132.0f;
        commands[1].editor = editor;
    }
    return api->submit_draw_commands(commands, editor ? 2u : 1u);
}
```

<!-- sdk-tabs:end -->

## 3. Lines, polylines and beziers

A line command draws one segment between two points with the stroke width from the style block. A polyline is an ordered point list, and the closed flag repeats the first point so the outline closes. An arc takes a centre, a radius and a start and end angle in radians, and it turns clockwise while screen Y grows downwards. Bezier takes three points for a quadratic curve or four for a cubic curve, followed by a style block and an optional segment count. Curve accepts a callable that maps a parameter from 0 to 1 to a point, which suits analytic shapes and sampling loops.

Every one of those curve helpers flattens into line commands before submission, with a default of 24 segments and counts clamped to 1 through 128. The C API has no curve kind, so a C mod runs the same arithmetic and submits the resulting line commands or a path stroke. A path stroke draws a round capped polyline from a vertex list of at least two points.

Submit a continuous path as one stroke to preserve its joins and opacity. The current host accepts up to 65,536 points per stroke command. Fill commands and the path builder retain their 1,024 point limit. Earlier hosts can reject a stroke above 1,024 points.

The latest C++ SDK also offers FlushClipBatches for large lists of filled demo shapes, text, images and paths with ellipse clips. It synthesizes balanced clip scopes at the submission boundaries. Each batch is accepted independently, and the call returns false if any batch is rejected. Use Flush for an atomic submission or when recording other states, effects or render targets.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

void AddLines(crimson::DrawList& batch) {
    const CrimsonColorRGBA line{255, 255, 255, 255};
    const crimson::Point trail[]{{24, 60}, {80, 40}, {140, 64}, {200, 44}};
    batch.Line({20, 20}, {220, 20}, {line, 2.0f});
    batch.Polyline(trail, 4, {line, 2.0f});
    batch.Polyline(trail, 4, {line, 1.0f}, true);
    batch.Arc({120, 140}, 40, 0.0f, 3.14159265f, {line, 2.0f}, 16);
    batch.Bezier({20, 200}, {60, 160}, {140, 240}, {200, 200}, {line, 2.0f});
    batch.Bezier({20, 260}, {90, 220}, {200, 260}, {line, 2.0f});
    batch.Curve([](float t) { return crimson::Point{24.0f + 200.0f * t, 300.0f - 40.0f * t}; },
                {line, 2.0f});
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 shipped no line, arc, bezier or curve call. The only polyline form it can reach is the
// forwarding helper below: it submits a path stroke on a current host and returns false when the
// host predates that kind or when the point count is out of range.
bool AddTrail(crimson::Client& client) {
    const CrimsonPathPoint trail[]{{24.0f, 60.0f}, {80.0f, 40.0f}, {140.0f, 64.0f}, {200.0f, 44.0f}};
    const CrimsonColorRGBA line{255, 255, 255, 255};
    return client.StrokePath(trail, 4, line, 2.0f);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"
#include <math.h>

int AddLines(const CrimsonModMenuApiV1* api) {
    const CrimsonColorRGBA line = {255, 255, 255, 255};
    CrimsonPathPoint arc[17];
    CrimsonDrawCommand commands[3] = {0};
    int i;
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_LINE;
    commands[0].left = 20.0f;
    commands[0].top = 20.0f;
    commands[0].right = 220.0f;
    commands[0].bottom = 20.0f;
    commands[0].stroke_width = 2.0f;
    commands[0].color = line;
    /* The C API has no curve kind, so the arc is flattened here, one point per segment. */
    for (i = 0; i < 17; ++i) {
        const double step = 3.14159265 * (double)i / 16.0;
        arc[i].x = 120.0f + 40.0f * (float)cos(step);
        arc[i].y = 140.0f + 40.0f * (float)sin(step);
    }
    commands[1].kind = CRIMSON_DRAW_PATH_STROKE;
    commands[1].left = 80.0f;
    commands[1].top = 140.0f;
    commands[1].right = 160.0f;
    commands[1].bottom = 180.0f;
    commands[1].stroke_width = 2.0f;
    commands[1].color = line;
    commands[1].path_points = arc;
    commands[1].path_point_count = 17;
    commands[2].kind = CRIMSON_DRAW_LINE;
    commands[2].left = 20.0f;
    commands[2].top = 200.0f;
    commands[2].right = 200.0f;
    commands[2].bottom = 160.0f;
    commands[2].stroke_width = 2.0f;
    commands[2].color = line;
    return api->submit_draw_commands(commands, 3);
}
```

<!-- sdk-tabs:end -->

## 4. Shapes

A rectangle command fills or outlines a box, and a positive corner radius moves it to the rounded rectangle kinds, with the radius clamped to half of the shorter side. An ellipse takes a centre and two radii, and a circle is the same kind with equal radii. Triangles, quads and general polygons are simple polygon fills and need no extra kind: a zero stroke width fills the closed outline, and a positive stroke width strokes it with round caps and joins. Polygon vertices must be a simple outline, up to 1024 points, at least three of them.

Fill and stroke therefore select a behaviour rather than a call, and the corner radius is read only by the rectangle kinds.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

void AddShapes(crimson::DrawList& batch) {
    const CrimsonColorRGBA fill{69, 223, 184, 255};
    const CrimsonColorRGBA edge{255, 255, 255, 255};
    const crimson::Point star[]{{40, 260}, {90, 300}, {150, 262}, {120, 320}};
    batch.Rect({20, 20}, {180, 80}, {fill, 0.0f}, 10.0f);
    batch.Rect({20, 92}, {180, 152}, {edge, 2.0f}, 10.0f);
    batch.Ellipse({240, 50}, 60.0f, 30.0f, {fill, 0.0f});
    batch.Circle({240, 130}, 30.0f, {edge, 2.0f});
    batch.Triangle({20, 200}, {180, 200}, {100, 150}, {fill, 0.0f});
    batch.Quad({220, 160}, {320, 170}, {300, 240}, {210, 226}, {fill, 0.0f});
    batch.Polygon(star, 4, {edge, 2.0f});
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 has no rectangle, ellipse, circle, polygon, triangle or quad operation. A 1.1.0 source
// drew shapes through the render context's Direct2D target, and that reserved field is null on a
// command layer, so the guard below is all a recompiled 1.1.0 source can run: nothing is drawn.
static void DrawShapes(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    (void)user_data;
    if (!ctx || !ctx->d2d1_render_target) return;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int AddShapes(const CrimsonModMenuApiV1* api) {
    const CrimsonColorRGBA fill = {69, 223, 184, 255};
    const CrimsonColorRGBA edge = {255, 255, 255, 255};
    const CrimsonPathPoint triangle[3] = {{20.0f, 200.0f}, {180.0f, 200.0f}, {100.0f, 150.0f}};
    CrimsonDrawCommand commands[4] = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[0].left = 20.0f;
    commands[0].top = 20.0f;
    commands[0].right = 180.0f;
    commands[0].bottom = 80.0f;
    commands[0].radius = 10.0f;
    commands[0].color = fill;
    commands[1].kind = CRIMSON_DRAW_ELLIPSE;
    commands[1].left = 180.0f;
    commands[1].top = 20.0f;
    commands[1].right = 300.0f;
    commands[1].bottom = 80.0f;
    commands[1].stroke_width = 2.0f;
    commands[1].color = edge;
    commands[2].kind = CRIMSON_DRAW_PATH_FILL;
    commands[2].left = 20.0f;
    commands[2].top = 150.0f;
    commands[2].right = 180.0f;
    commands[2].bottom = 200.0f;
    commands[2].color = fill;
    commands[2].path_points = triangle;
    commands[2].path_point_count = 3;
    commands[3].kind = CRIMSON_DRAW_FILL_RECT;
    commands[3].left = 220.0f;
    commands[3].top = 160.0f;
    commands[3].right = 320.0f;
    commands[3].bottom = 240.0f;
    commands[3].color = fill;
    return api->submit_draw_commands(commands, 4);
}
```

<!-- sdk-tabs:end -->

## 5. Path steps

The path builder records steps and submits them as a single path command. Path starts a contour at a point, MoveTo re-anchors the run and discards the earlier points, LineTo appends a straight segment, ArcTo appends a circular arc in radians, BezierTo appends a quadratic curve when it takes one control point and the end point, or a cubic curve when it takes two control points, and Close returns to the first point so a stroke closes its outline. Fill submits the run as a fill, which closes the outline implicitly, and Stroke submits it as a round capped outline with the given width.

Fill uses the nonzero winding rule. A single stroke applies its opacity once where its segments meet or cross. Separate stroke commands blend independently in submission order.

The builder owns a copy of the points, so a chained call needs no caller array and stays valid until submission. Each contour holds at most 1024 points, and exceeding that makes the submission fail. Clip reuses the finished contour as a closed polygon clip. The C API has no step calls at all: it receives a finished vertex list, so MoveTo, LineTo, ArcTo, BezierTo and Close happen in the mod's own code and a closed contour repeats its first point.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

bool AddPaths(crimson::DrawList& batch) {
    const CrimsonColorRGBA edge{249, 213, 152, 255};
    const CrimsonColorRGBA fill{69, 223, 184, 255};
    auto path = batch.Path({40, 200});
    path.LineTo({120, 140});
    path.ArcTo({120, 200}, 60.0f, -1.5707963f, 0.0f, 16);
    path.BezierTo({180, 240}, {220, 140}, {260, 200});
    path.Close();
    const bool stroked = path.Stroke(edge, 2.0f);
    // MoveTo starts a second contour on the same builder after the first submission.
    const bool filled = path.MoveTo({300, 260}).LineTo({360, 260}).LineTo({330, 320}).Fill(fill);
    return stroked && filled;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 has no step calls and no builder: MoveTo, LineTo, ArcTo, BezierTo and Close do not exist
// there. A 1.1.0 source passes a finished point array through the forwarding helper below, which
// submits a path fill on a current host and returns false on a host that predates that kind.
bool AddPaths(crimson::Client& client) {
    const CrimsonPathPoint triangle[]{{40.0f, 200.0f}, {120.0f, 140.0f}, {200.0f, 200.0f}};
    const CrimsonColorRGBA fill{69, 223, 184, 255};
    return client.FillPath(triangle, 3, fill);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int AddPaths(const CrimsonModMenuApiV1* api) {
    const CrimsonColorRGBA fill = {69, 223, 184, 255};
    const CrimsonColorRGBA edge = {249, 213, 152, 255};
    const CrimsonPathPoint closed[4] = {{40.0f, 200.0f}, {120.0f, 140.0f},
                                        {200.0f, 200.0f}, {40.0f, 200.0f}};
    const CrimsonPathPoint open[3] = {{300.0f, 260.0f}, {360.0f, 260.0f}, {330.0f, 320.0f}};
    CrimsonDrawCommand commands[2] = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_PATH_FILL;
    commands[0].left = 40.0f;
    commands[0].top = 140.0f;
    commands[0].right = 200.0f;
    commands[0].bottom = 200.0f;
    commands[0].color = fill;
    commands[0].path_points = closed;
    commands[0].path_point_count = 4;
    commands[1].kind = CRIMSON_DRAW_PATH_STROKE;
    commands[1].left = 300.0f;
    commands[1].top = 260.0f;
    commands[1].right = 360.0f;
    commands[1].bottom = 320.0f;
    commands[1].stroke_width = 2.0f;
    commands[1].color = edge;
    commands[1].path_points = open;
    commands[1].path_point_count = 3;
    return api->submit_draw_commands(commands, 2);
}
```

<!-- sdk-tabs:end -->

## 6. Images

An image command draws premultiplied BGRA8 pixels into a destination box. The pixel pointer, the width, the height, the stride and the byte count describe the source, and the stride must cover the width, four bytes per pixel. The source box crops the image: left, top, right and bottom in source pixels, where an all zero or degenerate box takes the whole image. Sampling clamps at the edges of the source box: the host stores the offsets from the source box to the first and last texel centers of the whole bitmap with each drawn instance, and the shader clamps the sampled UV to that texel-center range, so a cropped box, a padded sprite or a tiled fill never bleeds texels from neighbouring atlas content, and a rotated bitmap reads the same texels before and after rotation. A tint multiplies the image, and a zero tint alpha means no tinting at all.

Quad mapping places the image on four arbitrary corners with per corner texture coordinates, and it travels to the host as a mesh command. A mesh carries up to 1024 vertices and its indices are consumed before the call returns. The current native renderer accepts mesh commands through the unified drawing API.

A bitmap command carries the full pixel block on every submission, so the host uploads it into its atlas again for each frame. That suits a one-off image and wastes work on artwork redrawn every frame, which is what resident images are for. create_image uploads the pixels once and returns an identity that stays valid across frames until destroy_image; the CRIMSON_DRAW_IMAGE kind then draws that identity without pixels attached, carrying the source box, the multiply tint and an opacity between 0 and 1. The host registers the identity into its image atlas on first use inside a batch, and every frame after that costs one command. The resident image atlas is a texture array of independent 2048 by 2048 BGRA8 slices (16 MiB each), separate from the glyph atlas. It starts with one slice and grows by one slice whenever the current slice no longer fits a new registration, up to the driver array limit, and every slice owns an independent 0 through 1 sampling space, so images that already registered keep their sampling coordinates when new slices are added. A single image fits within one slice, so width and height each stay within 2048 pixels. Register a given image once, keep the identity for the session, and release it with destroy_image. Through the public submission, a released or unknown identity, a source box outside the image, or an opacity outside 0 through 1 makes the whole batch return 0. Only when the array reaches its slice cap does a new registration fail: that command is skipped, the rest of the batch continues, the failure is logged, and the repack happens at the next frame boundary rather than mid-frame, where it used to invalidate content already drawn. The latest C++ SDK wraps the pair in ResidentImage, which registers in its constructor and releases in its destructor.

The C++ RoundedImage helper wraps the image in a rounded polygon clip. In C, submit the polygon clip, the image and the matching pop in order.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

bool AddImages(crimson::DrawList& batch, const crimson::Surface& sprite) {
    const CrimsonColorRGBA tint{255, 255, 255, 255};
    const std::array<crimson::Point, 4> corners{{
        {20, 200}, {180, 220}, {160, 380}, {20, 360}}};
    batch.Image({20, 20}, {180, 180}, sprite);
    // Crop to a sixty four pixel square, then multiply by the tint.
    batch.Image({200, 20}, {360, 180}, sprite, {0, 0}, {64, 64}, tint);
    // Quad mapping: four corners with per corner texture coordinates.
    const bool mapped = batch.ImageQuad(corners, sprite, {tint, 0.0f});
    // Rounded corners are not an image parameter: the helper wraps the image in a closed clip.
    const bool rounded = batch.RoundedImage({200, 200}, {360, 280}, sprite, 12.0f);
    return mapped && rounded;
}

// Register the pixels once, then draw the identity every frame with a source box and an opacity.
crimson::ResidentImage RegisterBadge(crimson::Client& client, const std::vector<uint8_t>& pixels,
                                     uint32_t width, uint32_t height) {
    return client.CreateImage(pixels.data(), width, height, width * 4u, width * height * 4u);
}

void AddBadge(crimson::DrawList& batch, const crimson::ResidentImage& badge, uint32_t width,
              uint32_t height) {
    const CrimsonColorRGBA tint{255, 255, 255, 255};
    const crimson::Point far{float(width), float(height)};
    batch.Image({200, 400}, {360, 460}, badge, {0, 0}, far, tint, 0.8f);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 has no image, crop, tint, quad mapping, resident image or rounded image call. The render context target
// was the only pixel route, and it is null on a command layer, so this guard draws nothing.
static void DrawImage(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    (void)user_data;
    if (!ctx || !ctx->d2d1_render_target) return;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int AddImage(const CrimsonModMenuApiV1* api, const uint8_t* pixels,
             uint32_t width, uint32_t height) {
    const CrimsonColorRGBA tint = {255, 255, 255, 255};
    CrimsonDrawCommand command = {0};
    if (!api || !pixels || !width || !height) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    command.kind = CRIMSON_DRAW_BGRA;
    command.left = 20.0f;
    command.top = 20.0f;
    command.right = 180.0f;
    command.bottom = 180.0f;
    command.pixels = pixels;
    command.pixel_width = width;
    command.pixel_height = height;
    command.stride = width * 4u;
    command.byte_count = width * height * 4u;
    /* Crop the source box and multiply with the tint. An all zero box takes the whole image. */
    command.source_left = 0.0f;
    command.source_top = 0.0f;
    command.source_right = 64.0f;
    command.source_bottom = 64.0f;
    command.tint = tint;
    return api->submit_draw_commands(&command, 1);
}

int SubmitQuad(const CrimsonModMenuApiV1* api, const uint8_t* pixels,
               uint32_t width, uint32_t height) {
    const CrimsonColorRGBA white = {255, 255, 255, 255};
    CrimsonDrawMeshVertex vertices[4] = {0};
    const uint32_t indices[6] = {0, 1, 2, 0, 2, 3};
    CrimsonDrawCommand command = {0};
    if (!api || !pixels || !width || !height) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    vertices[0].x = 200.0f; vertices[0].y = 200.0f; vertices[0].u = 0.0f; vertices[0].v = 0.0f;
    vertices[1].x = 360.0f; vertices[1].y = 220.0f; vertices[1].u = 1.0f; vertices[1].v = 0.0f;
    vertices[2].x = 340.0f; vertices[2].y = 380.0f; vertices[2].u = 1.0f; vertices[2].v = 1.0f;
    vertices[3].x = 200.0f; vertices[3].y = 360.0f; vertices[3].u = 0.0f; vertices[3].v = 1.0f;
    vertices[0].color = white;
    vertices[1].color = white;
    vertices[2].color = white;
    vertices[3].color = white;
    command.kind = CRIMSON_DRAW_MESH;
    command.left = 200.0f;
    command.top = 200.0f;
    command.right = 360.0f;
    command.bottom = 380.0f;
    command.pixels = pixels;
    command.pixel_width = width;
    command.pixel_height = height;
    command.stride = width * 4u;
    command.byte_count = width * height * 4u;
    command.mesh_vertices = vertices;
    command.mesh_vertex_count = 4;
    command.mesh_indices = indices;
    command.mesh_index_count = 6;
    return api->submit_draw_commands(&command, 1);
}

/* Upload once, draw the identity each frame, release it on unload. */
uint64_t RegisterImage(const CrimsonModMenuApiV1* api, const uint8_t* pixels,
                       uint32_t width, uint32_t height) {
    if (!api || !pixels || !width || !height) return 0;
    if (!CRIMSON_API_HAS(*api, create_image)) return 0;
    return api->create_image(pixels, width, height, width * 4u, width * height * 4u);
}

int AddResidentImage(const CrimsonModMenuApiV1* api, uint64_t image_id) {
    const CrimsonColorRGBA tint = {255, 255, 255, 255};
    CrimsonDrawCommand command = {0};
    if (!api || !image_id) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    command.kind = CRIMSON_DRAW_IMAGE;
    command.left = 200.0f;
    command.top = 400.0f;
    command.right = 360.0f;
    command.bottom = 460.0f;
    command.image_id = image_id;
    command.image_opacity = 0.8f;
    command.source_left = 0.0f;
    command.source_top = 0.0f;
    command.source_right = 64.0f;
    command.source_bottom = 64.0f;
    command.tint = tint;
    return api->submit_draw_commands(&command, 1);
}

void ReleaseImage(const CrimsonModMenuApiV1* api, uint64_t image_id) {
    if (api && image_id && CRIMSON_API_HAS(*api, destroy_image)) api->destroy_image(image_id);
}
```

<!-- sdk-tabs:end -->

## 7. State scope for clip, transform and opacity

Clip, transform and opacity are scope commands that change how the following commands draw, and each scope is closed by a pop. A box clip intersects with the active clip, an ellipse clip uses its bounds as the ellipse, and a polygon clip takes up to 32 vertices and must be a simple outline. A transform composes an affine matrix with the active one, applying the child transform to geometry first, so the six values are read in row vector order. An opacity scope multiplies the alpha of later primitives and is clamped to 0 through 1. Both state kinds now also work inside the instance batch, where a batch carrying them used to return 0. The compose order matches the target route: the pushed transform multiplies on the left of the current one so the child transform applies to geometry first, and opacity multiplies on push so nesting compounds.

The depth limits are eight clips, four of them polygon clips, and eight nested layers. A pop restores the innermost of clip, transform or opacity. The instance batch ignores a pop on an empty stack; the public submission on a direct drawing target validates the whole state sequence before drawing, so an unmatched pop there makes the batch return 0, as does a pop that would close an open layer. Opacity multiplies per primitive and does not isolate overlapping primitives for group compositing, except inside a layer, where the GPU backend isolates the content offscreen and composites it once.

In the latest SDK a scope object pops itself when it leaves its brace, so an early return cannot leave state behind for the next command.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

void AddScopedContent(crimson::DrawList& batch) {
    const CrimsonColorRGBA fill{69, 223, 184, 255};
    const crimson::Point triangle[]{{20, 240}, {100, 300}, {20, 340}};
    {
        auto clip = batch.Clip({20, 20}, {200, 200});
        batch.Rect({0, 0}, {400, 300}, {fill, 0.0f});
    }
    {
        auto ellipse = batch.ClipEllipse({220, 20}, {420, 140});
        batch.Rect({200, 0}, {460, 200}, {fill, 0.0f});
    }
    {
        auto transform = batch.Transform(crimson::Transform2D::Rotation(0.3f));
        auto opacity = batch.Opacity(0.5f);
        batch.Circle({320, 260}, 40.0f, {fill, 0.0f});
    }
    {
        auto polygon = batch.ClipPath(triangle, 3);
        batch.Rect({0, 220}, {160, 360}, {fill, 0.0f});
    }
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 has no clip, transform or opacity scope: those kinds were added after the command batch
// itself. A 1.1.0 source applied clipping and alpha on the Direct2D target, which is null on a
// command layer, so the guard below leaves the frame unchanged.
static void DrawScoped(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    (void)user_data;
    if (!ctx || !ctx->d2d1_render_target) return;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int AddScopedContent(const CrimsonModMenuApiV1* api) {
    const CrimsonColorRGBA fill = {69, 223, 184, 255};
    const CrimsonPathPoint triangle[3] = {{20.0f, 240.0f}, {100.0f, 300.0f}, {20.0f, 340.0f}};
    CrimsonDrawCommand commands[8] = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    commands[0].kind = CRIMSON_DRAW_STATE_CLIP;
    commands[0].left = 20.0f;
    commands[0].top = 20.0f;
    commands[0].right = 200.0f;
    commands[0].bottom = 200.0f;
    commands[1].kind = CRIMSON_DRAW_FILL_RECT;
    commands[1].left = 0.0f;
    commands[1].top = 0.0f;
    commands[1].right = 400.0f;
    commands[1].bottom = 300.0f;
    commands[1].color = fill;
    commands[2].kind = CRIMSON_DRAW_STATE_POP;
    commands[3].kind = CRIMSON_DRAW_STATE_TRANSFORM;
    commands[3].state[0] = 0.9553365f;
    commands[3].state[1] = 0.2955202f;
    commands[3].state[2] = -0.2955202f;
    commands[3].state[3] = 0.9553365f;
    commands[3].state[4] = 0.0f;
    commands[3].state[5] = 0.0f;
    commands[4].kind = CRIMSON_DRAW_STATE_OPACITY;
    commands[4].state[0] = 0.5f;
    commands[5].kind = CRIMSON_DRAW_PATH_FILL;
    commands[5].left = 20.0f;
    commands[5].top = 240.0f;
    commands[5].right = 100.0f;
    commands[5].bottom = 340.0f;
    commands[5].color = fill;
    commands[5].path_points = triangle;
    commands[5].path_point_count = 3;
    commands[6].kind = CRIMSON_DRAW_STATE_POP;
    commands[7].kind = CRIMSON_DRAW_STATE_POP;
    /* One pop closes the opacity and the second closes the transform. */
    return api->submit_draw_commands(commands, 8);
}
```

<!-- sdk-tabs:end -->

## 8. Layer with filters

A layer scope isolates its content offscreen, applies bounds clipping and one group opacity, and optionally a filter chain. Filters belong to the layer alone: blur, shadow, colour matrix, tint and noise appear in CrimsonLayerFilter and never as a draw kind. A layer carries up to three filters, and up to eight layers may nest.

The filters now run on both routes. The instance batch renders the layer bounds into an offscreen target and composites the chain there on D3D11 and D3D12 alike, and a direct drawing target runs the same filters through its filtered layer push; a dual-backend pixel comparison matches within one 255th. matrix_amount blends the colour matrix from 0 to 1. The matrix itself is 5 rows by 4 columns in row major order, the first four rows holding each output channel's coefficients over the R, G, B and A inputs and the last row an additive offset, and edge selects how a blur samples outside the layer bounds: clamp, mirror or wrap.

Exceeding either cap refuses the whole batch through the public submission. A malformed filter declaration is refused loudly rather than silently ignored: a struct size too short to cover the fields the host reads, or an edge mode outside the enum. The recording route marks the chain rejected, draws the layer unfiltered and logs one line, so the rest of the batch survives; the public submission validates every filter before anything is drawn and returns 0 for the whole batch. Where a target cannot run filters at all, it draws the layer unfiltered, or skips the layer when the paint flags ask for that, and logs one line. Set include_game_frame to request a backdrop on a supported Present path. An unsupported renderer returns 0. If a supported renderer has no usable copy for a frame, the layer applies the requested fallback.

Local CPU filters are a different feature: the Surface helper offers blur, drop shadow, colour matrix, pattern tiling, masking and Porter Duff compositing on its own pixel buffer, and those run on the CPU when the mod calls them. They are not layer filters and they never reach the host.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

bool AddLayerWithFilter(crimson::DrawList& batch, crimson::Client& client) {
    // Filters run on both routes now, so the filtered submission is the one to send.
    // The edge argument selects clamp, mirror or wrap sampling outside the layer bounds.
    {
        auto layer = batch.Layer({20, 20}, {360, 200}, 0.6f,
                                 {crimson::LayerFilter::Blur(6.0f, 0.5f, CRIMSON_BLUR_EDGE_MIRROR)});
        batch.Rect({40, 40}, {340, 180}, {{69, 223, 184, 255}, 0.0f}, 8.0f);
    }
    return client.Submit(batch);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// The 1.1.0 SDK has no filter chain or game-frame backdrop helper.
static void RenderPlain(const CrimsonOverlayRenderContext* ctx, void* user_data) {
    auto* client = static_cast<crimson::Client*>(user_data);
    if (!ctx || !client || ctx->menu_open) return;
    client->DrawOverlayText(nullptr, "HUD active", 36.0f, 32.0f, 272.0f, 32.0f);
}

bool RegisterPlainLayer(crimson::Mod& mod, crimson::Client& client) {
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_CONTENT;
    layer.display_name = "Plain HUD";
    layer.on_render = &RenderPlain;
    layer.user_data = &client;
    return mod.SetOverlay("hud", &layer);
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int AddLayerWithFilter(const CrimsonModMenuApiV1* api, const char* mod_id) {
    CrimsonLayerFilter filter = {0};
    CrimsonLayerEffect layer = {0};
    CrimsonDrawPaint paint = {0};
    CrimsonDrawCommand commands[3] = {0};
    if (!api || !CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    filter.struct_size = sizeof(CrimsonLayerFilter);
    filter.kind = CRIMSON_LAYER_BLUR;
    filter.radius = 6.0f;
    filter.quality = 0.5f;
    filter.edge = CRIMSON_BLUR_EDGE_CLAMP;
    layer.struct_size = sizeof(CrimsonLayerEffect);
    layer.left = 20.0f;
    layer.top = 20.0f;
    layer.right = 360.0f;
    layer.bottom = 200.0f;
    layer.opacity = 0.6f;
    layer.filter_count = 1;
    layer.filters = &filter;
    layer.include_game_frame = 0;
    paint.struct_size = sizeof(CrimsonDrawPaint);
    paint.layer = &layer;
    commands[0].kind = CRIMSON_DRAW_LAYER_BEGIN;
    commands[0].left = 20.0f;
    commands[0].top = 20.0f;
    commands[0].right = 360.0f;
    commands[0].bottom = 200.0f;
    commands[0].paint = &paint;
    commands[1].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
    commands[1].left = 40.0f;
    commands[1].top = 40.0f;
    commands[1].right = 340.0f;
    commands[1].bottom = 180.0f;
    commands[1].radius = 8.0f;
    commands[1].color = (CrimsonColorRGBA){69, 223, 184, 255};
    commands[2].kind = CRIMSON_DRAW_LAYER_END;
    /* Filters run on both routes. A chain over three filters, or a malformed filter
       declaration, refuses the whole batch through this submission. */
    return api->submit_draw_commands(commands, 3);
}
```

<!-- sdk-tabs:end -->

## 9. Font info and flush

get_font_info fills CrimsonFontInfo with the copied game family name and a revision number. The caller fills struct_size, the family is a wide string of 256 elements, and the revision changes whenever font loading or a language change affects the loaded game font. It returns 1 on success, and 0 for a null pointer, a short structure size, or a family that is not ready yet, which is the normal state while the host prepares fonts in the background, so retry on the next frame. The result is a copy: there is no object to release.

Flush submits the recorded batch. The latest SDK offers DrawList::Flush and the equivalent Client::Submit overloads for a batch or for a command array. A submission accepts between one and 32768 commands. A batch above that limit, or a host without the submission slot, returns false, and a refused batch draws nothing. The batch clears itself after every submission, whether it succeeded or not, so the pattern is build, submit, and build again.

A 1.1.0 source has neither of these calls in a working form: copy_game_font and game_font_revision are empty compatibility stubs that return 0, and the font copy also clears the family byte and the collection pointer it was handed. 1.1.0 had no command batch, so there was nothing to flush.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
#include <crimson_mod_menu.hpp>

bool ReadFontAndFlush(crimson::Client& client, crimson::DrawList& batch, CrimsonFontInfo& info) {
    if (!client.FontInfo(info)) return false;
    // The family name is a copy in info.family and the revision identifies the loaded generation.
    batch.Rect({20, 20}, {320, 80}, {{18, 18, 18, 200}}, 6);
    batch.Text({32, 28}, {308, 72}, "Prepared", nullptr);
    // Submit sends the batch and clears it, so a retry after a failure starts from an empty batch.
    return client.Submit(batch);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include <crimson_mod_menu.hpp>

// 1.1.0 font reads are retired: copy_game_font and game_font_revision are empty stubs that return
// 0, and the copy also writes a zero family byte and a null collection into the caller's storage.
// 1.1.0 had no command batch, so no flush call exists to pair with this read.
bool ReadLegacyFont(const CrimsonModMenuApiV1& api, wchar_t* family, uint32_t capacity) {
    void* collection = nullptr;
    if (!CRIMSON_API_HAS(api, copy_game_font)) return false;
    return api.copy_game_font(family, capacity, &collection) != 0;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int ReadFontAndFlush(const CrimsonModMenuApiV1* api, const CrimsonDrawCommand* commands,
                     uint32_t count) {
    CrimsonFontInfo info = {0};
    if (!api || !commands || !count) return 0;
    if (!CRIMSON_API_HAS(*api, get_font_info)) return 0;
    info.struct_size = sizeof(CrimsonFontInfo);
    if (!api->get_font_info(&info)) return 0;
    if (!CRIMSON_API_HAS(*api, submit_draw_commands)) return 0;
    return api->submit_draw_commands(commands, count);
}
```

<!-- sdk-tabs:end -->

## Choosing an operation

Draw text when the content is a label or an informational line, and measure it first when the layout depends on the width. Draw shapes when the content is geometry the menu owns, and reach for a path when the geometry needs mixed segments or a partial outline. Use an image when the content is pixels the mod already prepared, and keep pixel preparation outside the frame loop. Reach for a clip, a transform or an opacity scope when one group of commands needs the same restriction, and keep the brace scope so the state cannot leak into the next command.

Layers suit content that must keep drawing while the menu is closed, and a custom row or page callback suits content that lives inside the menu. A layer is also the only place where group opacity isolates overlapping primitives, which is what a translucent panel over its own shadow needs.

## See also

[Text and Editors](Text.md) for editor results and text styles, [Fonts](Fonts.md) for the game font policy, [Overlays](Overlays.md) for layer lifetime and the overlay settings the player controls, [Pages](Pages.md) for custom page and row draw callbacks, [Charts](Charts.md) for sampled panels, and [Versions](Versions.md) for capability checks and table growth.
