# Toasts

Toasts are short, non-modal notifications such as "Player X wants to join", "Saved", or "Connection lost". They appear in a screen corner whether or not the settings menu is open, fade and slide in and out, and never take keyboard, mouse, or gamepad input. Each toast shows the mod's display name, an optional title, and the message, with an accent color for its severity.

Toasts are an optional extension exported by the host. They are not part of the v1 function table, so the registration ABI and existing tables are unchanged. Resolve the exports with GetProcAddress, or use the C++ client, and treat a missing export as an older host without toast support.

## Exports

| Export | Return | Parameters | Meaning |
| --- | --- | --- | --- |
| CrimsonModMenu_ShowToast | uint64_t | const char* mod_id, const CrimsonToast* toast | Queue a toast; returns its ID, or 0 when rejected |
| CrimsonModMenu_UpdateToast | int | const char* mod_id, uint64_t toast_id, const CrimsonToast* toast | Replace a present toast's content and restart its timer |
| CrimsonModMenu_DismissToast | int | const char* mod_id, uint64_t toast_id | Fade out a visible toast early or remove a waiting one |

The matching function pointer types are CrimsonModMenuShowToastFn, CrimsonModMenuUpdateToastFn, and CrimsonModMenuDismissToastFn in crimson_mod_menu_toast_api.h. All three can be called from any thread, but not from DllMain. The host copies every string before returning.

| CrimsonToast field | Meaning |
| --- | --- |
| struct_size | At least sizeof(CrimsonToast) |
| severity | CRIMSON_TOAST_INFO, CRIMSON_TOAST_SUCCESS, CRIMSON_TOAST_WARNING, or CRIMSON_TOAST_ERROR; unknown values use info |
| title_utf8 | Optional single-line title, up to 128 bytes |
| text_utf8 | Required message, up to 512 bytes; up to four lines are shown |
| duration_ms | Display time after the toast appears; 0 selects 4000, other values are clamped to 1500 through 15000 |
| flags | CRIMSON_TOAST_FLAG_PLAY_SOUND plays one menu cue when the toast appears; other bits are ignored |

Longer strings are cut at a character boundary. The mod's display name is its localized name when the menu has loaded it, otherwise its fallback name or mod ID.

## Rejections and limits

ShowToast returns 0 when the mod is not registered, the text is missing or empty, struct_size is too small, the player turned toasts off, or the mod exceeded its rate limit. The rate limit allows a burst of five toasts per mod, then one more per second.

| Limit | Behavior |
| --- | --- |
| Visible | At most four toasts at once; further toasts wait and appear in order as space frees |
| Per mod | At most six visible and waiting toasts; a new toast drops that mod's oldest waiting toast |
| Total | At most 24 toasts; a new toast drops the oldest waiting toast of any mod |
| Waiting | A toast that waits longer than 30 seconds without appearing is discarded |

UpdateToast and DismissToast return 0 when the toast is gone, belongs to another mod, or is already fading out (for UpdateToast). Dismissing a toast that is already fading out returns 1. Unregistering a mod removes all of its toasts immediately.

## Player settings

The General page has a Mod Notifications section. Show Mod Notifications turns toasts off entirely and removes any that are visible. Notification Position anchors them to the top right, stacking downward, or to the bottom right above the menu's button bar, stacking upward. Both are stored in the Notifications section of [Configuration](Configuration.md).

## Presentation

Toasts render above overlays, the menu, and dialogs, and use the menu's own fonts, colors, row material, and HDR handling. They scale with the viewport like the menu and stay in the corner of the physical screen on ultrawide displays. While no toast is visible, the host does no per-frame work for them.

## C++ client

Client::Connect resolves the toast exports when present. HasToasts reports support, and Toasts returns the resolved pointers. Mod::ShowToast accepts text, severity, title, duration, and flags, or a complete CrimsonToast. Mod::UpdateToast and Mod::DismissToast take the returned ID.

```cpp
crimson::Client client;
crimson::Mod mod(client, "my_coop_mod");
if (client.Connect() && mod.Register(registration)) {
    const auto id = mod.ShowToast("Player X wants to join", CRIMSON_TOAST_INFO, "Join request", 0,
                                  CRIMSON_TOAST_FLAG_PLAY_SOUND);
    // Later, from any thread:
    const CrimsonToast joined{sizeof(CrimsonToast), CRIMSON_TOAST_SUCCESS, "Join request", "Player X joined", 0, 0};
    mod.UpdateToast(id, joined);
}
```

Without the C++ client, resolve CrimsonModMenu_ShowToast from the host module with GetProcAddress and call it with a filled CrimsonToast. A null pointer means the host predates toasts; fall back to logging or a [dialog](Dialogs.md) if the message matters.
