# Custom Pages and Rows

Custom pages provide a complete interactive view. Custom rows place mod drawing inside a settings list. Both receive CrimsonCustomRenderContext and use the host's virtual 1920 by 1080 coordinate system.

## open_custom_page

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered owner |
| page_id | Stable page identity |
| callbacks | CrimsonModCustomPageCallbacks descriptor |
| user_data | State passed to the page callbacks |

The operation returns 1 when accepted and 0 otherwise. A registered mod can open a page directly. When the menu is closed, the request opens the menu on a following frame. The active page is presented within the menu's navigation and input context.

## Page callbacks

| Member | Arguments before user_data | Purpose |
| --- | --- | --- |
| on_enter | page_id | Initialize interactive page state on entry |
| on_render | page_id, ctx | Draw the page each frame |
| on_input | page_id, ev | Return a positive result when consuming the event, or 0 for host handling |
| on_exit | page_id | Release page state on exit |

Page entry and exit execute on the render thread as the host processes the page transition. Worker threads can request page changes. Keep callbacks and user_data valid until the transition and active callbacks finish.

close_custom_page takes mod_id and returns 1 when it closes the matching active page. A null or empty mod_id requests closure of the current page regardless of owner. Use your own mod_id for ordinary cleanup.

## CrimsonCustomRenderContext

| Field | Meaning |
| --- | --- |
| d2d1_render_target | Borrowed ID2D1RenderTarget pointer for the current draw |
| dwrite_factory | Borrowed IDWriteFactory pointer |
| left, top, right, bottom | Available draw region in virtual coordinates |
| mouse_x, mouse_y | Mouse position in the same coordinate space |
| focused | Positive when focused |
| hovered | Positive when hovered |
| input_device | 0 for keyboard and mouse, 1 for gamepad |
| lang_code | Active language code |

Derive layout from the provided region each frame. The available region can change when the virtual keyboard opens. Keep drawing inside those bounds and restore any render state your drawing changes.

## Custom rows

Expose a CRIMSON_CONTROL_CUSTOM_ROW item with constraints.custom_height. Supply on_custom_row_enter, on_custom_row_exit, on_custom_row_render, and on_custom_row_input in the mod registration as needed.

Row callbacks receive tab_key and item_key before the context or event. Use those keys to select the row's state. Change custom_height through update_item when the row's content expands or collapses.

Set read_only to 1 for a display-only row. It is drawn and contributes to the page's scroll range, while focus, input, enter and exit callbacks are skipped. Its render context reports focused and hovered as zero. Keyboard and gamepad navigation can scroll through a large display block or a page containing only display blocks without selecting them.

Set read_only to 0 for an interactive row. The C++ helper is CustomRow(key, title, height = 64.0f, desc = nullptr, focusable = false). Pass true as the final argument for interactive content. Existing helper calls default to display-only behavior; existing C descriptors retain their declared read_only value.

An interactive selected row receives normalized Up, Down, Left, Right, Activate, Back and Reset actions before the corresponding ordinary page behavior. Return nonzero to consume an action and zero to allow host handling. Explicit page shortcuts retain their normal precedence. The menu toggle, normally F5, and tab changes remain available. A selected interactive row has a Select keyguide; clicking it sends the same Activate action as the keyboard or gamepad. Custom rows alone do not add Save or Restore defaults guides.

A direct left click sends CRIMSON_INPUT_MOUSE_DOWN with mouse_button equal to 1 and virtual mouse coordinates. When the callback returns zero, the host follows with a normalized Activate action. Handle the mouse event and return nonzero when coordinates determine the action, so that the fallback does not execute it again. Direction and activation events are delivered once. The mouse wheel continues scrolling the list. A focused interactive row receives exit when focus leaves, the tab changes or the menu closes.

Keep interaction state in the mod's owned model and initialize it before publishing the row. Rendering and input callbacks must stay short; queue persistence and decoding on a worker. Only consume navigation while the row needs it, and return zero for Back when the player is ready to leave. Stop worker updates before unregistering, retain callback state until unregister returns, and release drawing resources when their render target changes. See [Examples](Examples.md) for a complete input callback.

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

key_code uses a Win32 virtual key or XInput mask according to the event. char_code carries the character value. mouse_button is 0 for unspecified, 1 for left, 2 for right, and 3 for middle. Stick axes range from negative 1 to positive 1.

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

get_visible_items takes mod_id, out_items, max_count, and out_total_count. A positive result indicates a valid query. A different active mod or an empty visible list produces a total of zero.

Query the count using a null out_items and zero max_count, then provide an array of CrimsonVisibleItemInfo for up to max_count entries. out_total_count reports the full current total. Each entry contains tab_key, item_key, top, bottom, is_focused, is_hovered, and two reserved bytes.

The geometry uses virtual 1080p coordinates. top, bottom, is_focused, and is_hovered are a copy of the frame that was queried; call again for newer layout. is_hovered marks the first focusable row under the mouse pointer.

The tab_key and item_key strings are owned by the menu and are read-only. They remain valid after the call returns, across later frames, and on any thread, until your mod_id is unregistered; the same key returns the same pointer each time. Copy them if you need them after unregistering.

See [Examples](Examples.md) for an editor page with complete entry, rendering, and exit callbacks.
