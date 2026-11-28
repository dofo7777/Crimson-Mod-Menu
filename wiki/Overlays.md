# Overlay Layers

Overlay layers draw mod content over the game scene. They can remain active while the settings menu is closed. The settings menu appears above mod layers.

## set_overlay_layer

The parameters are mod_id, layer_id, and layer, a pointer to CrimsonOverlayLayer. The owner must be registered. A result of 1 means the request succeeded; 0 indicates an invalid request or an unavailable target.

A null layer removes the named layer. A populated descriptor creates a layer or changes selected fields on an existing layer. The pair of mod_id and layer_id identifies it.

| CrimsonOverlayLayer field | Meaning |
| --- | --- |
| fields | Bitmask specifying the fields supplied by this request |
| display_name | Label shown in overlay settings; a null pointer uses layer_id |
| on_render | CrimsonModOverlayRenderFn callback |
| user_data | Persistent callback state |
| z_order | Signed drawing order |
| enabled | Positive to draw, zero to disable |

## Field masks

| Constant | Value | Fields changed |
| --- | --- | --- |
| CRIMSON_OVERLAY_CONTENT | 1 | display_name, on_render, user_data |
| CRIMSON_OVERLAY_ORDER | 2 | z_order |
| CRIMSON_OVERLAY_ENABLED | 4 | enabled |
| CRIMSON_OVERLAY_ALL | 7 | All fields |

Creation requires CONTENT and a valid on_render callback. A new layer defaults to enabled with order zero for fields omitted at creation. Use ALL and enabled equal to zero to create an initially disabled layer.

An update changes the fields selected by its mask. For example, supply ENABLED and enabled equal to 1 to show an existing layer, or ORDER and z_order equal to 20 to change its placement. Higher order values draw above lower ones.

## Render callback

CrimsonModOverlayRenderFn receives layer_id, ctx, and user_data. Draw during this callback using the supplied target. Keep expensive work in mod state prepared ahead of rendering.

| CrimsonOverlayRenderContext field | Meaning |
| --- | --- |
| d2d1_render_target | Borrowed ID2D1RenderTarget for this frame |
| dwrite_factory | Borrowed IDWriteFactory |
| width, height | Screen dimensions in pixels |
| menu_open | 1 while the settings menu is open |
| hdr_mode | 0 for SDR, 1 for scRGB, 2 for HDR10 PQ |
| paper_white_nits | Reference white luminance for HDR presentation |
| font_collection | Borrowed game IDWriteFontCollection when available |
| font_family_name | Recommended game font family for the current language |

Overlay dimensions use screen pixels. Custom menu pages use the virtual coordinate system described in [Pages](Pages.md). Use the dimensions of the callback that performs the drawing.

## Input and visibility

Overlay callbacks provide drawing access while gameplay input remains with the game. Use a custom page for interactive editing. menu_open lets a layer adapt its content while the settings menu is visible.

Players can adjust layer visibility and order through the host's overlay settings. The mod can also change these fields at runtime with set_overlay_layer.

## Querying layer state

The optional CrimsonModMenu_OverlayState export accepts mod_id and layer_id and returns 0 for an absent layer, 1 for a disabled layer, or 2 for an enabled layer. Resolve it as CrimsonModMenuOverlayStateFn and check availability separately from the v1 function table.

A worker can use this query to follow changes made in the overlay settings. It reports layer registration and enabled state, while actual presentation also depends on callback availability and the current rendering session.

## Lifetime

Keep the render callback and user_data alive while the layer is registered and during an active draw. Remove the layer and finish active callbacks before releasing that state. unregister_mod also removes the owner's layers.

See [Examples](Examples.md) for creating a layer, drawing text, and changing its enabled state.
