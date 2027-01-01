# Custom Pages and Rows

For a fullscreen editor with a GPU texture, see [preview pages and capture exclusion](Capture-and-Streams.md#preview-pages-and-capture-exclusion) and [preview input](Capture-and-Streams.md#preview-input).

Custom pages provide a complete interactive view. Custom rows place mod drawing inside a settings list. Both receive CrimsonCustomRenderContext and use the host's virtual 1920 by 1080 coordinate system.

## open_custom_page

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered owner |
| page_id | Stable page identity |
| callbacks | CrimsonModCustomPageCallbacks descriptor |
| user_data | State passed to the page callbacks |

The operation returns 1 when accepted and 0 otherwise. A registered mod can open a page directly. When the menu is closed, the request opens the menu on a following frame. The active page is presented within the menu's navigation and input context.

close_custom_page takes mod_id and returns 1 when it closes the matching active page. Use your own mod_id for ordinary cleanup.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Open a custom full page with automatic callback exception containment and close handling.
void OpenInspectorPage(crimson::App& app) {
    app.OpenPage(
        "inspector_page",
        [&app](const CrimsonCustomRenderContext& ctx) {
            app.Client().Text("Press Back to return",
                ctx.left + 24.0f, ctx.top + 24.0f,
                380.0f, 36.0f);
        },
        [&app](const CrimsonCustomInputEvent& ev) {
            if (ev.kind == CRIMSON_INPUT_ACTION && ev.action == CRIMSON_NAV_BACK) {
                app.ClosePage();
                return true;
            }
            return false;
        });
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
static int OnLegacyPageInput(const CrimsonCustomInputEvent* ev, void* user) {
    auto* mod = static_cast<crimson::Mod*>(user);
    if (ev && ev->kind == CRIMSON_INPUT_ACTION && ev->action == CRIMSON_NAV_BACK && mod) {
        mod->ClosePage();
        return 1;
    }
    return 0;
}

bool OpenInspectorPageLegacy(crimson::Mod& mod, CrimsonModCustomPageCallbacks callbacks) {
    callbacks.on_input = &OnLegacyPageInput;
    return mod.OpenPage("inspector_page", callbacks, &mod);
}
```

#### C API

```c
static int OnPageInputC(const CrimsonCustomInputEvent* ev, void* user) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user;
    if (ev && ev->kind == CRIMSON_INPUT_ACTION && ev->action == CRIMSON_NAV_BACK && api && api->close_custom_page) {
        api->close_custom_page("com.example.preview");
        return 1;
    }
    return 0;
}

int OpenInspectorPageC(const CrimsonModMenuApiV1* api, CrimsonModCustomPageCallbacks cb) {
    if (!api || !CRIMSON_API_HAS(*api, open_custom_page)) return 0;
    cb.on_input = OnPageInputC;
    return api->open_custom_page("com.example.preview", "inspector_page", &cb, (void*)api);
}
```

<!-- sdk-tabs:end -->

## Page callbacks & render context

| Member | Arguments before user_data | Purpose |
| --- | --- | --- |
| on_enter | page_id | Initialize interactive page state on entry |
| on_render | page_id, ctx | Draw the page each frame |
| on_input | page_id, ev | Return positive when consuming the event, or 0 for host handling |
| on_exit | page_id | Release page state on exit |

| CrimsonCustomRenderContext field | Meaning |
| --- | --- |
| d2d1_render_target | Reserved legacy field. Always null; drawing uses command submission |
| dwrite_factory | Reserved legacy field. Always null; use MeasureText for host text metrics |
| left, top, right, bottom | Available draw region in virtual coordinates |
| mouse_x, mouse_y | Mouse position in the same coordinate space |
| focused | Positive when focused |
| hovered | Positive when hovered |
| input_device | 0 for keyboard and mouse, 1 for gamepad |
| lang_code | Active language code |

Derive layout from the provided region each frame. The available region can change when the virtual keyboard opens. Keep drawing inside those bounds and restore any render state your drawing changes. Submit text, shapes and images with [drawing commands](Overlays.md#submitting-commands) inside the callback, and keep borrowed inputs alive until submission returns.

## Custom rows

Expose a CRIMSON_CONTROL_CUSTOM_ROW item with constraints.custom_height. Supply custom row enter, exit, render, and input callbacks. Set read_only to 1 for a display-only row, or 0 for an interactive focusable row.

An interactive selected row receives normalized Up, Down, Left, Right, Activate, Back and Reset actions before ordinary list navigation. Return nonzero to consume an action and zero to allow host handling.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Register an interactive inline custom row with per-row render and input handlers.
void AddInteractiveRow(crimson::App::SectionBuilder& sec, int& cursor) {
    sec.CustomRow("MiniSelector", "Interactive Selector", 84.0f, true)
       .Description("Draws a custom inline selector inside the settings list.")
       .OnRender([](const CrimsonCustomRenderContext& ctx) {
           (void)ctx;
       })
       .OnInput([&cursor](const CrimsonCustomInputEvent& ev) {
           if (ev.kind == CRIMSON_INPUT_ACTION && ev.action == CRIMSON_NAV_RIGHT) {
               ++cursor;
               return true;
           }
           return false;
       });
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonModSettingItem MakeInteractiveRowLegacy() {
    return crimson::CustomRow(
        "MiniSelector",
        "Interactive Selector",
        84.0f,
        "Draws a custom inline selector inside the settings list.",
        true);
}
```

#### C API

```c
CrimsonModSettingItem MakeInteractiveRowC(void) {
    CrimsonModSettingItem item = {0};
    item.key = "MiniSelector";
    item.title = "Interactive Selector";
    item.description = "Draws a custom inline selector inside the settings list.";
    item.control_type = CRIMSON_CONTROL_CUSTOM_ROW;
    item.constraints.custom_height = 84.0f;
    item.read_only = 0; // Set to 0 so enter, render, input, and exit callbacks run
    return item;
}
```

<!-- sdk-tabs:end -->

## Input events

CrimsonCustomInputEvent identifies its payload through kind. action contains a normalized navigation value for CRIMSON_INPUT_ACTION.

| Kind | Value | Relevant payload |
| --- | --- | --- |
| CRIMSON_INPUT_ACTION | 0 | action |
| CRIMSON_INPUT_KEY_DOWN | 1 | key_code |
| CRIMSON_INPUT_KEY_UP | 2 | key_code |
| CRIMSON_INPUT_CHAR | 3 | char_code |
| CRIMSON_INPUT_MOUSE_MOVE | 4 | mouse_x, mouse_y |
| CRIMSON_INPUT_MOUSE_DOWN | 5 | mouse_button, mouse_x, mouse_y |
| CRIMSON_INPUT_MOUSE_UP | 6 | mouse_button, mouse_x, mouse_y |
| CRIMSON_INPUT_MOUSE_WHEEL | 7 | wheel_delta, mouse_x, mouse_y |
| CRIMSON_INPUT_GAMEPAD_BUTTON | 8 | key_code |
| CRIMSON_INPUT_GAMEPAD_AXIS | 9 | axis_lx, axis_ly |

| Navigation value | Numeric value | Meaning |
| --- | --- | --- |
| CRIMSON_NAV_NONE | 0 | Unspecified action |
| CRIMSON_NAV_UP | 1 | Move up |
| CRIMSON_NAV_DOWN | 2 | Move down |
| CRIMSON_NAV_LEFT | 3 | Move left |
| CRIMSON_NAV_RIGHT | 4 | Move right |
| CRIMSON_NAV_ACTIVATE | 5 | Confirm or activate |
| CRIMSON_NAV_BACK | 6 | Return |
| CRIMSON_NAV_RESET | 7 | Restore defaults |
| CRIMSON_NAV_SAVE | 8 | Save |
| CRIMSON_NAV_PREV_TAB | 9 | Previous tab |
| CRIMSON_NAV_NEXT_TAB | 10 | Next tab |

## Visible settings

get_visible_items reports currently visible rows in virtual 1080p coordinates along with focus and hover state. Query the count first or use App::GetVisibleItems in the Latest C++ SDK.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Query visible settings rows and their virtual 1080p bounds.
void InspectVisibleRows(crimson::App& app) {
    const std::vector<CrimsonVisibleItemInfo> visible = app.GetVisibleItems();
    for (const auto& row : visible) {
        if (row.is_focused) {
            // row.tab_key, row.item_key, row.top, and row.bottom are ready to use
        }
    }
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void InspectVisibleRowsLegacy(crimson::Mod& mod) {
    uint32_t total = 0;
    if (!mod.GetVisibleItems(nullptr, 0, &total) || total == 0) return;
    std::vector<CrimsonVisibleItemInfo> items(total);
    mod.GetVisibleItems(items.data(), total, &total);
}
```

#### C API

```c
void InspectVisibleRowsC(const CrimsonModMenuApiV1* api, CrimsonVisibleItemInfo* buf, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, get_visible_items)) return;
    uint32_t total = 0;
    if (api->get_visible_items("com.example.preview", buf, cap, &total)) {
        (void)total;
    }
}
```

<!-- sdk-tabs:end -->

## Third level pages with menu controls

Register a tab with the rows the page needs, including any text fields and standalone buttons. Pass its key to open_custom_page_ex with CRIMSON_PAGE_HOST_CONTROLS. Set the options size and leave the custom callbacks empty. Crimson Mod Menu renders the registered rows, loads their content on demand and routes input through its usual controls. The flag is mutually exclusive with CRIMSON_PAGE_TRANSPARENT.

OpenControlsPage in the C++ App wrapper builds these options. A return of zero means the request was rejected. A return of one means it was accepted for rendering. The tab must still be available when the page opens. Back restores the previous menu page or returns to gameplay if the menu was closed when the request started. Use a managed tab for transient text such as unsent comments that should stay out of the settings store.

The optional set_item_function_icon operation gives a registered row a CrimsonFunctionIcon from the shared menu atlas. Check it with CRIMSON_API_HAS. Passing CRIMSON_FUNCTION_ICON_NONE removes the icon. The C++ App method is SetItemFunctionIcon. Other row actions and sounds keep their regular settings behavior.

## Transparent and layout modes for third level pages

open_custom_page_ex, set_mod_custom_page, and set_tab_custom_page accept CrimsonCustomPageOptions flags to control the canvas area and backdrop. CRIMSON_PAGE_TRANSPARENT removes the menu's full-screen background and page sheet so the game scene remains visible behind undrawn areas. CRIMSON_PAGE_NO_TABBAR keeps the base frame (version label, decorative lines, and bottom keyguide) while omitting the top tab bar and expanding the default canvas top into the tab bar band. CRIMSON_PAGE_FULLSCREEN expands the default canvas across the full third-level viewport safe area while retaining the bottom keyguide and Esc back navigation. Navigation, text editors, and dialogs keep working in all modes.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Open a transparent third-level page by passing true as the transparent flag.
void OpenHudPreviewPage(crimson::App& app) {
    app.OpenPage(
        "hud_preview",
        [](const CrimsonCustomRenderContext& ctx) {
            // Game scene remains visible behind undrawn areas
            (void)ctx;
        },
        [&app](const CrimsonCustomInputEvent& ev) {
            if (ev.kind == CRIMSON_INPUT_ACTION && ev.action == CRIMSON_NAV_BACK) {
                app.ClosePage();
                return true;
            }
            return false;
        },
        {},
        {},
        true);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
bool OpenTransparentPageLegacy(crimson::Mod& mod,
                               const CrimsonModCustomPageCallbacks& callbacks,
                               void* ownedPageState) {
    CrimsonCustomPageOptions options{};
    options.struct_size = sizeof(options);
    options.flags = CRIMSON_PAGE_TRANSPARENT;
    options.callbacks = callbacks;
    options.user_data = ownedPageState;
    return mod.OpenPage("hud_preview", options);
}
```

#### C API

```c
int OpenTransparentPageC(const CrimsonModMenuApiV1* api,
                         const CrimsonModCustomPageCallbacks* callbacks,
                         void* user_data) {
    if (!api || !CRIMSON_API_HAS(*api, open_custom_page_ex) || !callbacks) return 0;
    CrimsonCustomPageOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.flags = CRIMSON_PAGE_TRANSPARENT;
    opts.callbacks = *callbacks;
    opts.user_data = user_data;
    return api->open_custom_page_ex("com.example.preview", "hud_preview", &opts);
}
```

<!-- sdk-tabs:end -->

When a worker closes a page that has entered, on_exit is delivered on the rendering thread. The callback can arrive even when no menu is visible. A replacement page delivers the previous page's exit callback before its first entry callback. Closing a page before its first entry does not trigger on_exit. Keep callback state alive until on_exit and every outstanding render callback have finished.

Initialize page state before calling OpenPage, keep callback state alive through on_exit and unregister, restore borrowed rendering state before returning from on_render, and stop producers before releasing state.

open_custom_page_owned adds host managed page state lifetime. It accepts CrimsonCustomPageOptions together with a CrimsonCallbackLifetime holding thread safe retain and release functions. The host takes one reference while the page is accepted and returns it after on_exit ran and every render snapshot or queued callback that still refers to the page finished. A page replaced by a later open releases its state after its own on_exit completes, and a page closed by the player releases it once the close finished. Both callbacks run exactly once per accepted page, so reference counted state never leaks and never outlives its exit callback.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
int OpenOwnedPage(crimson::App& app, PageState* state) {
    const auto& api = app.Client().Api();
    if (!CRIMSON_API_HAS(api, open_custom_page_owned) || !state) return 0;
    CrimsonCustomPageOptions options{};
    options.struct_size = sizeof(options);
    options.callbacks.on_render = RenderPage;
    options.callbacks.on_exit = ExitPage;
    options.user_data = state;
    CrimsonCallbackLifetime lifetime{RetainPageState, ReleasePageState};
    return api.open_custom_page_owned("com.example.preview", "hud_preview", &options, &lifetime);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
int OpenOwnedPage(const crimson::Client& client, PageState* state) {
    const auto& api = client.Api();
    if (!CRIMSON_API_HAS(api, open_custom_page_owned) || !state) return 0;
    CrimsonCustomPageOptions options{};
    options.struct_size = sizeof(options);
    options.callbacks.on_render = RenderPage;
    options.callbacks.on_exit = ExitPage;
    options.user_data = state;
    CrimsonCallbackLifetime lifetime{RetainPageState, ReleasePageState};
    return api.open_custom_page_owned("com.example.preview", "hud_preview", &options, &lifetime);
}
```

#### C API

```c
int OpenOwnedPage(const CrimsonModMenuApiV1* api, PageState* state) {
    if (!api || !state || !CRIMSON_API_HAS(*api, open_custom_page_owned)) return 0;
    CrimsonCustomPageOptions options = {0};
    options.struct_size = sizeof(options);
    options.callbacks.on_render = RenderPage;
    options.callbacks.on_exit = ExitPage;
    options.user_data = state;
    CrimsonCallbackLifetime lifetime = {RetainPageState, ReleasePageState};
    return api->open_custom_page_owned("com.example.preview", "hud_preview", &options, &lifetime);
}
```

<!-- sdk-tabs:end -->

A refused call takes no reference, and the caller keeps ownership of the state.

## Custom settings tabs and mod entry pages

Mods can bind a custom canvas to an individual settings tab with set_tab_custom_page, or declare a third level custom page as the mod's entry view with set_mod_custom_page. Both share the CrimsonModMenuApiV1 function table and retain full compatibility with registration API v1 and API v1.

When set_tab_custom_page is bound to a tab key, the top tab bar remains visible and interactive for switching tabs, while the content area below renders through the tab's callbacks. Passing null options restores the tab to a standard host settings list.

When set_mod_custom_page is bound, opening the mod from the mod list enters the third level custom page directly without showing an intermediate tab bar, and pressing Back returns straight to the mod list. Passing null options restores the standard two level settings view.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Bind a custom canvas to a settings tab and a direct custom entry page for the mod.
void ConfigureCustomPages(crimson::App& app) {
    app.SetTabCustomPage(
        "visuals",
        [&app](const CrimsonCustomRenderContext& ctx) {
            app.DrawControl("general", "EnableFeature", ctx.left + 20.0f, ctx.top + 20.0f, ctx.right - 20.0f, ctx.top + 73.0f);
        });

    app.SetModCustomPage(
        "mod_home",
        [&app](const CrimsonCustomRenderContext& ctx) {
            app.DrawControl("general", "EnableFeature", ctx.left + 20.0f, ctx.top + 20.0f, ctx.right - 20.0f, ctx.top + 73.0f);
        });
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
bool ConfigureCustomPagesLegacy(crimson::Mod& mod, const CrimsonCustomPageOptions& tabOpts, const CrimsonCustomPageOptions& modOpts) {
    return mod.SetTabCustomPage("visuals", &tabOpts) && mod.SetModCustomPage("mod_home", &modOpts);
}
```

#### C API

```c
int ConfigureCustomPagesC(const CrimsonModMenuApiV1* api, const CrimsonCustomPageOptions* tabOpts, const CrimsonCustomPageOptions* modOpts) {
    if (!api || !CRIMSON_API_HAS(*api, set_tab_custom_page) || !CRIMSON_API_HAS(*api, set_mod_custom_page)) return 0;
    return api->set_tab_custom_page("com.example.preview", "visuals", tabOpts) &&
           api->set_mod_custom_page("com.example.preview", "mod_home", modOpts);
}
```

<!-- sdk-tabs:end -->

## Embedding controls and theme palette

Inside on_render of a custom page, custom tab, or custom row, draw_control renders any registered setting item inside the given virtual 1920 by 1080 rectangle using Crimson Mod Menu's control visuals and input handling. Registered defaults, localization, callbacks, and persistence continue to work automatically. Popups such as dropdown lists, file browsers, confirmation modals, multiline text editors, keybind capture, and tooltips render above the page without being clipped by the control rectangle.

Single-row controls including toggles, sliders, numbers, dropdowns, enum buttons, buttons, empty rows, reorder items, date, time, file and font pickers, keybinds, gamepad binds, single-line and multiline text, progress bars, status badges, and color headers are supported directly. Multi-row expandable sub-items (multi-select option lists and color channel sub-rows) and tables require a standard host list or CRIMSON_PAGE_HOST_CONTROLS.

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered mod identifier |
| tab_key | Tab key owning the registered item (tab content is loaded lazily if needed) |
| item_key | Setting item key |
| left, top, right, bottom | Control bounds in virtual 1920 by 1080 coordinates |
| options | Optional CrimsonControlDrawOptions pointer, or null for defaults |

CrimsonControlDrawOptions fields:

| Field | Type | Meaning |
| --- | --- | --- |
| struct_size | uint32_t | Caller must set sizeof(CrimsonControlDrawOptions) |
| flags | uint32_t | Bitmask of CrimsonControlDrawFlags |
| label_ratio | float | Optional ratio of left title width to total rectangle width (0 uses host default) |

CrimsonControlDrawFlags values:

| Flag | Value | Meaning |
| --- | --- | --- |
| CRIMSON_CONTROL_DRAW_DEFAULT | 0 | Draw row plate, title, and right-side control |
| CRIMSON_CONTROL_DRAW_NO_BACKGROUND | 1 | Omit the row background plate (for mod-drawn cards) |
| CRIMSON_CONTROL_DRAW_CONTROL_ONLY | 2 | Omit left title and expand or center the control body inside the rectangle |
| CRIMSON_CONTROL_DRAW_VISUAL_ONLY | 4 | Draw appearance only without registering hit bounds or capturing input |

draw_control returns a bitmask of CrimsonControlDrawState flags:

| Flag | Meaning |
| --- | --- |
| CRIMSON_CONTROL_STATE_HOVERED | Pointer is inside the control rectangle |
| CRIMSON_CONTROL_STATE_FOCUSED | Control holds shared host focus |
| CRIMSON_CONTROL_STATE_CHANGED | Value changed since the previous draw |
| CRIMSON_CONTROL_STATE_ACTIVATED | Control was activated |
| CRIMSON_CONTROL_STATE_POPUP_OPEN | An associated popup, editor, or capture is open |
| CRIMSON_CONTROL_STATE_EXIT_UP | Focused control did not consume Up navigation |
| CRIMSON_CONTROL_STATE_EXIT_DOWN | Focused control did not consume Down navigation |
| CRIMSON_CONTROL_STATE_EXIT_LEFT | Focused control did not consume Left navigation |
| CRIMSON_CONTROL_STATE_EXIT_RIGHT | Focused control did not consume Right navigation |

CrimsonThemePalette fields filled by get_theme_palette (set struct_size to sizeof(CrimsonThemePalette) before calling):

| Field | Meaning |
| --- | --- |
| white, gold, yellow | Primary text, focused accent, and title accent colors |
| text_dim, disabled | Secondary description text and disabled control color |
| panel_bg, row_hover | Translucent panel background and hover wash tint |
| gauge_fill, gauge_back, gauge_border | Slider track fill, trough background, and border colors |
| status_ok, status_warning, status_error | Semantic green, warning gold, and error red colors |

Call focus_control to assign shared host focus to an embedded control or pass null for item_key to clear it. While an embedded control is focused or clicked, the host processes control interactions (slider dragging, arrow stepping, toggles, dropdowns, keybind capture, inline or multiline text editing, and file pickers) before passing unconsumed directional exit signals back to the page. Call get_theme_palette to read the active CrimsonThemePalette colors so custom visuals match the native menu.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
void RenderWithControls(crimson::App& app, const CrimsonCustomRenderContext& ctx) {
    CrimsonThemePalette palette{};
    app.GetThemePalette(palette);

    const uint32_t state = app.DrawControl(
        "general", "Intensity",
        ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 620.0f, ctx.top + 73.0f);
    if (state & CRIMSON_CONTROL_STATE_EXIT_DOWN) {
        app.FocusControl("general", "ApplyAction");
    }
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void RenderWithControlsLegacy(const crimson::Mod& mod, const CrimsonCustomRenderContext& ctx) {
    CrimsonThemePalette palette{};
    mod.GetThemePalette(palette);
    const uint32_t state = mod.DrawControl(
        "general", "Intensity",
        ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 620.0f, ctx.top + 73.0f);
    if (state & CRIMSON_CONTROL_STATE_EXIT_DOWN) {
        mod.FocusControl("general", "ApplyAction");
    }
}
```

#### C API

```c
void RenderWithControlsC(const CrimsonModMenuApiV1* api, const CrimsonCustomRenderContext* ctx) {
    if (!api || !CRIMSON_API_HAS(*api, draw_control)) return;
    CrimsonThemePalette palette = {0};
    palette.struct_size = sizeof(palette);
    if (CRIMSON_API_HAS(*api, get_theme_palette)) api->get_theme_palette(&palette);

    const uint32_t state = api->draw_control(
        "com.example.preview", "general", "Intensity",
        ctx->left + 20.0f, ctx->top + 20.0f, ctx->left + 620.0f, ctx->top + 73.0f, NULL);
    if ((state & CRIMSON_CONTROL_STATE_EXIT_DOWN) && CRIMSON_API_HAS(*api, focus_control)) {
        api->focus_control("com.example.preview", "general", "ApplyAction");
    }
}
```

<!-- sdk-tabs:end -->

## Embedded control examples by type

Every single-row control registered in a tab can be drawn inside a custom page, custom tab, or custom row using draw_control. Register the items normally in get_tab_content (the host loads the tab lazily if the player has not visited it), then call draw_control in on_render with a 1920 by 1080 rectangle.

### Toggle (CRIMSON_CONTROL_TOGGLE)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "FeatureEnabled", x, y, x + 600.0f, y + 53.0f);
if (state & CRIMSON_CONTROL_STATE_CHANGED) { /* value toggled */ }
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "FeatureEnabled", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "FeatureEnabled", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Slider (CRIMSON_CONTROL_SLIDER)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "Opacity", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "Opacity", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "Opacity", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Number (CRIMSON_CONTROL_NUMBER)

Supports arrow stepping and activating to edit the number directly.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "MaxCount", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "MaxCount", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "MaxCount", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Dropdown (CRIMSON_CONTROL_DROPDOWN)

Supports arrow cycling and opens the searchable picker modal above the page when option_count exceeds 256.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "PresetMode", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "PresetMode", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "PresetMode", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Enum button (CRIMSON_CONTROL_ENUM_BUTTON)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "ProfileSelect", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "ProfileSelect", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "ProfileSelect", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Button & empty row (CRIMSON_CONTROL_BUTTON, CRIMSON_CONTROL_EMPTY_ROW)

Supports optional confirm_message confirmation modals rendered above the page, and CRIMSON_CONTROL_DRAW_CONTROL_ONLY for standalone button plates.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
CrimsonControlDrawOptions opts{};
opts.struct_size = sizeof(opts);
opts.flags = CRIMSON_CONTROL_DRAW_NO_BACKGROUND | CRIMSON_CONTROL_DRAW_CONTROL_ONLY;
const uint32_t state = app.DrawControl("general", "ApplyAction", x, y, x + 240.0f, y + 53.0f, &opts);
if (state & CRIMSON_CONTROL_STATE_ACTIVATED) { /* button triggered */ }
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonControlDrawOptions opts{};
opts.struct_size = sizeof(opts);
opts.flags = CRIMSON_CONTROL_DRAW_NO_BACKGROUND | CRIMSON_CONTROL_DRAW_CONTROL_ONLY;
const uint32_t state = mod.DrawControl("general", "ApplyAction", x, y, x + 240.0f, y + 53.0f, &opts);
```

#### C API

```c
CrimsonControlDrawOptions opts = {0};
opts.struct_size = sizeof(opts);
opts.flags = CRIMSON_CONTROL_DRAW_NO_BACKGROUND | CRIMSON_CONTROL_DRAW_CONTROL_ONLY;
const uint32_t state = api->draw_control("com.example.preview", "general", "ApplyAction", x, y, x + 240.0f, y + 53.0f, &opts);
```

<!-- sdk-tabs:end -->

### Keybind & gamepad bind (CRIMSON_CONTROL_KEYBIND, CRIMSON_CONTROL_GAMEPAD_BIND)

Activating enters host keybind or gamepad capture; Delete clears the binding and Esc or B cancels capture.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t keyState = app.DrawControl("general", "ToggleKey", x, y, x + 600.0f, y + 53.0f);
const uint32_t padState = app.DrawControl("general", "TogglePad", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t keyState = mod.DrawControl("general", "ToggleKey", x, y, x + 600.0f, y + 53.0f);
const uint32_t padState = mod.DrawControl("general", "TogglePad", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### C API

```c
const uint32_t keyState = api->draw_control("com.example.preview", "general", "ToggleKey", x, y, x + 600.0f, y + 53.0f, NULL);
const uint32_t padState = api->draw_control("com.example.preview", "general", "TogglePad", x, y + 60.0f, x + 600.0f, y + 113.0f, NULL);
```

<!-- sdk-tabs:end -->

### Single-line & multiline text (CRIMSON_CONTROL_TEXT, CRIMSON_CONTROL_MULTILINE_TEXT)

Activating starts inline text editing (with IME & virtual keyboard support) or opens the multiline editor modal above the page.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t singleState = app.DrawControl("general", "ProfileName", x, y, x + 600.0f, y + 53.0f);
const uint32_t multiState = app.DrawControl("general", "Notes", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t singleState = mod.DrawControl("general", "ProfileName", x, y, x + 600.0f, y + 53.0f);
const uint32_t multiState = mod.DrawControl("general", "Notes", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### C API

```c
const uint32_t singleState = api->draw_control("com.example.preview", "general", "ProfileName", x, y, x + 600.0f, y + 53.0f, NULL);
const uint32_t multiState = api->draw_control("com.example.preview", "general", "Notes", x, y + 60.0f, x + 600.0f, y + 113.0f, NULL);
```

<!-- sdk-tabs:end -->

### Date & time (CRIMSON_CONTROL_DATE, CRIMSON_CONTROL_TIME)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t dateState = app.DrawControl("general", "TargetDate", x, y, x + 600.0f, y + 53.0f);
const uint32_t timeState = app.DrawControl("general", "TargetTime", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t dateState = mod.DrawControl("general", "TargetDate", x, y, x + 600.0f, y + 53.0f);
const uint32_t timeState = mod.DrawControl("general", "TargetTime", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### C API

```c
const uint32_t dateState = api->draw_control("com.example.preview", "general", "TargetDate", x, y, x + 600.0f, y + 53.0f, NULL);
const uint32_t timeState = api->draw_control("com.example.preview", "general", "TargetTime", x, y + 60.0f, x + 600.0f, y + 113.0f, NULL);
```

<!-- sdk-tabs:end -->

### Reorder item (CRIMSON_CONTROL_REORDER_ITEM)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "LayerOrder0", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "LayerOrder0", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "LayerOrder0", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### File path & font picker (CRIMSON_CONTROL_FILE_PATH, CRIMSON_CONTROL_FONT)

Activating opens the full-screen file browser, folder selector, save dialog, or font picker above the custom page.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t fileState = app.DrawControl("general", "ExportPath", x, y, x + 600.0f, y + 53.0f);
const uint32_t fontState = app.DrawControl("general", "DisplayFont", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t fileState = mod.DrawControl("general", "ExportPath", x, y, x + 600.0f, y + 53.0f);
const uint32_t fontState = mod.DrawControl("general", "DisplayFont", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### C API

```c
const uint32_t fileState = api->draw_control("com.example.preview", "general", "ExportPath", x, y, x + 600.0f, y + 53.0f, NULL);
const uint32_t fontState = api->draw_control("com.example.preview", "general", "DisplayFont", x, y + 60.0f, x + 600.0f, y + 113.0f, NULL);
```

<!-- sdk-tabs:end -->

### Range slider (CRIMSON_CONTROL_RANGE_SLIDER)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const uint32_t state = app.DrawControl("general", "ValueRange", x, y, x + 600.0f, y + 53.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const uint32_t state = mod.DrawControl("general", "ValueRange", x, y, x + 600.0f, y + 53.0f);
```

#### C API

```c
const uint32_t state = api->draw_control("com.example.preview", "general", "ValueRange", x, y, x + 600.0f, y + 53.0f, NULL);
```

<!-- sdk-tabs:end -->

### Progress bar & status badge (CRIMSON_CONTROL_PROGRESS_BAR, CRIMSON_CONTROL_STATUS_BADGE)

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
app.DrawControl("status", "ScanProgress", x, y, x + 600.0f, y + 53.0f);
app.DrawControl("status", "WorkerState", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
mod.DrawControl("status", "ScanProgress", x, y, x + 600.0f, y + 53.0f);
mod.DrawControl("status", "WorkerState", x, y + 60.0f, x + 600.0f, y + 113.0f);
```

#### C API

```c
api->draw_control("com.example.preview", "status", "ScanProgress", x, y, x + 600.0f, y + 53.0f, NULL);
api->draw_control("com.example.preview", "status", "WorkerState", x, y + 60.0f, x + 600.0f, y + 113.0f, NULL);
```

<!-- sdk-tabs:end -->

### Color preview & long text (CRIMSON_CONTROL_COLOR, CRIMSON_CONTROL_COLOR_RGB, CRIMSON_CONTROL_LONG_TEXT)

Color items render their swatch and hex header inside the rectangle. Long text items render their description block or attached chart.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
app.DrawControl("general", "AccentColor", x, y, x + 600.0f, y + 53.0f);
app.DrawControl("status", "TelemetryChart", x, y + 60.0f, x + 600.0f, y + 240.0f);
```

#### Legacy 1.1.0 C++ SDK

```cpp
mod.DrawControl("general", "AccentColor", x, y, x + 600.0f, y + 53.0f);
mod.DrawControl("status", "TelemetryChart", x, y + 60.0f, x + 600.0f, y + 240.0f);
```

#### C API

```c
api->draw_control("com.example.preview", "general", "AccentColor", x, y, x + 600.0f, y + 53.0f, NULL);
api->draw_control("com.example.preview", "status", "TelemetryChart", x, y + 60.0f, x + 600.0f, y + 240.0f, NULL);
```

<!-- sdk-tabs:end -->

### Keyguide icon & keyguide button (draw_keyguide)

Draws a standalone keyguide icon (when label is null or empty) or a full keyguide button with icon, label, hover highlight, and optional hold progress ring inside any custom page or custom row rectangle. Packed keyboard keys (CRIMSON_KEY_HINT_PACK_VK2 through 4) and gamepad button masks switch automatically with the active input device.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
CrimsonKeyguideDrawOptions iconOnly{};
iconOnly.struct_size = sizeof(iconOnly);
iconOnly.keyboard_vk = CRIMSON_KEY_HINT_PACK_VK2('Q', 'E');
iconOnly.gamepad_button = 0x0300u; // LB + RB
app.DrawKeyguide(x, y, x + 120.0f, y + 40.0f, iconOnly);

CrimsonKeyguideDrawOptions button{};
button.struct_size = sizeof(button);
button.label = "Confirm";
button.keyboard_vk = 'F';
button.gamepad_button = 0x1000u; // A
const uint32_t state = app.DrawKeyguide(x + 140.0f, y, x + 360.0f, y + 40.0f, button);
if (state & CRIMSON_CONTROL_STATE_ACTIVATED) { /* clicked */ }
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonKeyguideDrawOptions button{};
button.struct_size = sizeof(button);
button.label = "Confirm";
button.keyboard_vk = 'F';
button.gamepad_button = 0x1000u;
const uint32_t state = mod.DrawKeyguide(x, y, x + 220.0f, y + 40.0f, button);
```

#### C API

```c
CrimsonKeyguideDrawOptions button = {0};
button.struct_size = sizeof(button);
button.label = "Confirm";
button.keyboard_vk = 'F';
button.gamepad_button = 0x1000u;
const uint32_t state = api->draw_keyguide(x, y, x + 220.0f, y + 40.0f, &button);
if (state & CRIMSON_CONTROL_STATE_ACTIVATED) { /* clicked */ }
```

<!-- sdk-tabs:end -->

Both draw_keyguide and set_mod_key_hints display up to four icons. Gamepad combinations follow the [saved button order](Bindings.md#playstation-buttons). CRIMSON_KEYGUIDE_DRAW_ICON_RIGHT places the entire group after the label. The hold ring and press effect use the first icon. A mask with no supported icon returns zero from draw_keyguide.

| Category | Codes or macros | Rendered icon |
| --- | --- | --- |
| Mouse buttons & motion | 0x01 (VK_LBUTTON), 0x02 (VK_RBUTTON), 0x04 (VK_MBUTTON), 0x05 (VK_XBUTTON1), 0x06 (VK_XBUTTON2) | Mouse Left, Mouse Right, Mouse Move, Mouse Side X1, Mouse Side X2 |
| Arrow keys & cluster | 0x25 (Left), 0x26 (Up), 0x27 (Right), 0x28 (Down), CRIMSON_KEY_HINT_VK_ARROWS | Individual arrows or full 4-arrow cluster |
| Packed key pairs (such as A & D, W & S, Q & E) | CRIMSON_KEY_HINT_PACK_VK2('A', 'D'), CRIMSON_KEY_HINT_PACK_VK2('W', 'S'), CRIMSON_KEY_HINT_PACK_VK2('Q', 'E') | Side-by-side dual key icons |
| Packed 3 or 4 key sets | CRIMSON_KEY_HINT_PACK_VK3(vk1, vk2, vk3), CRIMSON_KEY_HINT_PACK_VK4(vk1, vk2, vk3, vk4) | Up to 4 packed key icons in one keyguide |
| Wide modifier & navigation keys | 0x08 (Backspace), 0x09 (Tab), 0x0D (Enter), 0x10 (Shift), 0x11 (Ctrl), 0x12 (Alt), 0x14 (CapsLock), 0x1B (Esc), 0x20 (Space), 0x21 (PgUp), 0x22 (PgDn), 0x23 (End), 0x24 (Home), 0x2D (Ins), 0x2E (Del) | Wide game keycap icons |
| Letters, digits, F1–F12, numpad & OEM | 'A'–'Z', '0'–'9', VK_F1–VK_F12, VK_NUMPAD0–VK_NUMPAD9, OEM punctuation | Standard game keycap icons |
| Gamepad D-Pad & face buttons | Bits 0–3 (D-Pad Up, Down, Left, Right), Bits 12–15 (A, B, X, Y or Cross, Circle, Square, Triangle) | Xbox or PlayStation icons based on host icon style |
| Gamepad shoulders, triggers, sticks & menu | Bits 4–5 (Start, Back), Bits 6–7 (LS, RS), Bits 8–9 (LB, RB), Bits 16–17 (LT, RT or L2, R2) | Back uses View on Xbox and the Share or Create symbol on PlayStation |
| Native PlayStation touchpad click | CRIMSON_GAMEPAD_TOUCHPAD, bit 18 (262144) | Touchpad icon in both styles. Combine it with other bits for a chord |

The example below uses API version 1 and registration ABI version 1. All three SDK forms draw the same Apply prompt through the same CrimsonModMenuApiV1 function table, with a packed keyboard pair and a physical touchpad plus L1 chord. Check the returned state and keep the render callback and its state alive for the full drawing operation.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Draw one Apply prompt with two keyboard icons and two controller icons.
uint32_t DrawApplyKeyguide(crimson::App& app, float x, float y) {
    CrimsonKeyguideDrawOptions options{};
    options.struct_size = sizeof(options);
    options.label = "Apply";
    options.keyboard_vk = CRIMSON_KEY_HINT_PACK_VK2('Q', 'E');
    options.gamepad_button = CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER;
    options.flags = CRIMSON_KEYGUIDE_DRAW_ICON_RIGHT;
    return app.DrawKeyguide(x, y, x + 260.0f, y + 40.0f, options);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Draw the same prompt through the legacy Mod wrapper.
uint32_t DrawApplyKeyguideLegacy(crimson::Mod& mod, float x, float y) {
    CrimsonKeyguideDrawOptions options{};
    options.struct_size = sizeof(options);
    options.label = "Apply";
    options.keyboard_vk = CRIMSON_KEY_HINT_PACK_VK2('Q', 'E');
    options.gamepad_button = CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER;
    options.flags = CRIMSON_KEYGUIDE_DRAW_ICON_RIGHT;
    return mod.DrawKeyguide(x, y, x + 260.0f, y + 40.0f, options);
}
```

#### C API

```c
/* Draw the same prompt through the shared version 1 table. */
uint32_t DrawApplyKeyguideC(const CrimsonModMenuApiV1* api, float x, float y) {
    CrimsonKeyguideDrawOptions options = {0};
    if (!api || !CRIMSON_API_HAS(*api, draw_keyguide)) return 0;
    options.struct_size = sizeof(options);
    options.label = "Apply";
    options.keyboard_vk = CRIMSON_KEY_HINT_PACK_VK2('Q', 'E');
    options.gamepad_button = CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER;
    options.flags = CRIMSON_KEYGUIDE_DRAW_ICON_RIGHT;
    return api->draw_keyguide(x, y, x + 260.0f, y + 40.0f, &options);
}
```

<!-- sdk-tabs:end -->

### Scrollbar & scroll container (draw_scrollbar, begin_scroll_area, end_scroll_area)

draw_scrollbar draws the 13px settings scrollbar track and noise thumb, handling thumb dragging, track clicks, and mouse wheel events inside the given bounds. Returns CRIMSON_CONTROL_STATE_CHANGED when the offset updates. begin_scroll_area and end_scroll_area wrap draw_scrollbar with automatic viewport clipping and auto-scroll-into-view when keyboard or gamepad focus moves to an item outside the visible region.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
CrimsonScrollbarDrawOptions sb{};
sb.struct_size = sizeof(sb);
sb.offset = scrollOffset;
sb.content_height = 900.0f;
sb.viewport_height = 360.0f;
if (app.BeginScrollArea(x, y, x + 760.0f, y + 360.0f, sb, &scrollOffset)) {
    const float rowY = y - scrollOffset;
    app.DrawControl("tab_general", "Feature.Enabled", x, rowY, x + 740.0f, rowY + 53.0f);
    app.EndScrollArea();
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonScrollbarDrawOptions sb{};
sb.struct_size = sizeof(sb);
sb.offset = scrollOffset;
sb.content_height = 900.0f;
sb.viewport_height = 360.0f;
if (mod.Api().begin_scroll_area(x, y, x + 760.0f, y + 360.0f, &sb, &scrollOffset)) {
    const float rowY = y - scrollOffset;
    mod.Api().draw_control("my_mod", "tab_general", "Feature.Enabled", x, rowY, x + 740.0f, rowY + 53.0f, nullptr);
    mod.Api().end_scroll_area();
}
```

#### C API

```c
CrimsonScrollbarDrawOptions sb = {0};
sb.struct_size = sizeof(sb);
sb.offset = scrollOffset;
sb.content_height = 900.0f;
sb.viewport_height = 360.0f;
if (api->begin_scroll_area(x, y, x + 760.0f, y + 360.0f, &sb, &scrollOffset)) {
    const float rowY = y - scrollOffset;
    api->draw_control("my_mod", "tab_general", "Feature.Enabled", x, rowY, x + 740.0f, rowY + 53.0f, NULL);
    api->end_scroll_area();
}
```

<!-- sdk-tabs:end -->

### Tab bar (draw_tab_bar)

Draws a game tab bar with hover glow, active underline, and mouse click or PrevTab & NextTab switching. When the labels need more space than the available width, the bar divides that width evenly among all tabs. Use short localized labels.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
const char* titles[] = {"Overview", "Details"};
CrimsonTabBarDrawOptions tb{};
tb.struct_size = sizeof(tb);
tb.titles = titles;
tb.tab_count = 2;
tb.active_index = activeTab;
app.DrawTabBar(x, y, x + 600.0f, y + 42.0f, tb, &activeTab);
```

#### Legacy 1.1.0 C++ SDK

```cpp
const char* titles[] = {"Overview", "Details"};
CrimsonTabBarDrawOptions tb{};
tb.struct_size = sizeof(tb);
tb.titles = titles;
tb.tab_count = 2;
tb.active_index = activeTab;
mod.DrawTabBar(x, y, x + 600.0f, y + 42.0f, tb, &activeTab);
```

#### C API

```c
const char* titles[] = {"Overview", "Details"};
CrimsonTabBarDrawOptions tb = {0};
tb.struct_size = sizeof(tb);
tb.titles = titles;
tb.tab_count = 2;
tb.active_index = activeTab;
api->draw_tab_bar(x, y, x + 600.0f, y + 42.0f, &tb, &activeTab);
```

<!-- sdk-tabs:end -->

### Section header & panel sheet (draw_section_header, draw_panel_sheet)

draw_section_header renders either a plain section header with L-shaped fade lines or a collapsible header with chevron and row background. Collapsible headers participate in keyboard and gamepad up/down focus navigation alongside embedded controls and keyguide buttons, highlighting automatically and activating on Enter or gamepad A. draw_panel_sheet draws the dark charcoal and noise panel plate for cards and containers.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
app.DrawPanelSheet(x, y, x + 620.0f, y + 320.0f, 0.95f);

CrimsonSectionHeaderDrawOptions sec{};
sec.struct_size = sizeof(sec);
sec.title = "General Options";
sec.flags = CRIMSON_SECTION_HEADER_COLLAPSIBLE | (expanded ? CRIMSON_SECTION_HEADER_EXPANDED : 0u);
if (app.DrawSectionHeader(x + 12.0f, y + 12.0f, x + 608.0f, y + 58.0f, sec) & CRIMSON_CONTROL_STATE_ACTIVATED) {
    expanded = !expanded;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
mod.DrawPanelSheet(x, y, x + 620.0f, y + 320.0f, 0.95f);
CrimsonSectionHeaderDrawOptions sec{};
sec.struct_size = sizeof(sec);
sec.title = "General Options";
sec.flags = CRIMSON_SECTION_HEADER_DEFAULT;
mod.DrawSectionHeader(x + 12.0f, y + 12.0f, x + 608.0f, y + 58.0f, sec);
```

#### C API

```c
api->draw_panel_sheet(x, y, x + 620.0f, y + 320.0f, 0.95f);
CrimsonSectionHeaderDrawOptions sec = {0};
sec.struct_size = sizeof(sec);
sec.title = "General Options";
sec.flags = CRIMSON_SECTION_HEADER_DEFAULT;
api->draw_section_header(x + 12.0f, y + 12.0f, x + 608.0f, y + 58.0f, &sec);
```

<!-- sdk-tabs:end -->
