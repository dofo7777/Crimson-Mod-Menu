# Toast Notifications

A Toast is a notification submitted explicitly by a mod. It can appear during gameplay with the menu closed and captures no keyboard, mouse or controller input. Use it for short results such as a saved preset or a completed action. Use [Dialogs](Dialogs.md) when a player must answer a question.

All Toast operations belong to the version 1 function table that the C++ Client negotiates during Connect, and each one has a Mod and App method. A rejection returns zero from ShowToast and false from UpdateToast, DismissToast and CancelToast, so no capability check is required. The API and registration ABI versions remain 1.

## Styles & timing

| Style | Value | Content and placement |
| --- | --- | --- |
| CRIMSON_TOAST_SHORT | 0 | A centered single line near the top of the viewport, with a game patterned background |
| CRIMSON_TOAST_PANEL | 1 | A panel toward the upper left, with a game ink label, wrapping body text and an optional title |
| CRIMSON_TOAST_EVENT | 2 | An event notification toward the upper left, with an ink backdrop, an optional gold title, an optional subtitle and wrapping white body text |

CrimsonToastDefaults initializes a short Toast with 3,000 milliseconds of visible hold time and 500 milliseconds each for entrance and exit. Both transitions are enabled by default. Mods can set their own timings; zero skips the corresponding transition.

| CrimsonToast field | Contract |
| --- | --- |
| struct_size | sizeof(CrimsonToast), or CRIMSON_TOAST_BYTES_V1 for a descriptor without subtitle |
| style | CRIMSON_TOAST_SHORT, CRIMSON_TOAST_PANEL or CRIMSON_TOAST_EVENT |
| title | Optional UTF 8 title, up to CRIMSON_TOAST_MAX_TITLE_BYTES (256); empty for SHORT |
| subtitle | Optional UTF 8 subtitle, up to CRIMSON_TOAST_MAX_SUBTITLE_BYTES (256); PANEL and EVENT only |
| message | Required nonempty UTF 8 text, up to CRIMSON_TOAST_MAX_TEXT_BYTES (1,024); SHORT rejects tabs and line breaks |
| duration_ms | Hold duration from 1 through 60,000 milliseconds |
| fade_in_ms | Entrance duration from 0 through 60,000 milliseconds |
| fade_out_ms | Exit duration from 0 through 60,000 milliseconds |
| reserved | Zero |

Text must be null terminated, readable and unchanged throughout a call. The host copies the text and scalar options before returning. Localize the text before submission; existing notifications keep the text submitted with them.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Submit Short, Panel, or Event style Toasts directly from crimson::App.
CrimsonToastHandle NotifyCompletion(crimson::App& app) {
    // Short centered single line (default style and 3000 ms duration)
    app.Toast("Configuration saved.");

    // Event banner with gold title and subtitle
    return app.Toast(
        "All managed hooks passed validation.",
        "Diagnostics Complete",
        CRIMSON_TOAST_EVENT,
        4000,
        "Zero conflicts found");
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonToastHandle NotifyCompletionLegacy(crimson::Mod& mod) {
    auto toast = CrimsonToastDefaults();
    toast.style = CRIMSON_TOAST_EVENT;
    toast.title = "Diagnostics Complete";
    toast.subtitle = "Zero conflicts found";
    toast.message = "All managed hooks passed validation.";
    toast.duration_ms = 4000;
    return mod.ShowToast(toast);
}
```

#### C API

```c
CrimsonToastHandle NotifyCompletionC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, show_toast)) return 0;
    CrimsonToast toast = CrimsonToastDefaults();
    toast.style = CRIMSON_TOAST_EVENT;
    toast.title = "Diagnostics Complete";
    toast.subtitle = "Zero conflicts found";
    toast.message = "All managed hooks passed validation.";
    toast.duration_ms = 4000;
    return api->show_toast("example_mod", &toast);
}
```

<!-- sdk-tabs:end -->

## Operations & updates

| Member | Parameters | Result |
| --- | --- | --- |
| show_toast | mod_id, const CrimsonToast* toast | Nonzero CrimsonToastHandle on acceptance, zero on rejection |
| update_toast | mod_id, handle, const CrimsonToast* toast | 1 replaces an owned notification, otherwise 0 |
| dismiss_toast | mod_id, handle | 1 requests removal of an owned notification, otherwise 0 |
| cancel_toast | mod_id, handle | 1 removes an owned notification immediately, otherwise 0 |

Register the mod before submitting notifications. Crimson Mod Menu uses overwrite mode: submitting a new Toast cancels and replaces any active notification immediately so rapid updates never back up in a queue. UpdateToast replaces the message and options of the active Toast and restarts its timing on the next rendered frame. DismissToast fades out an active Toast cleanly; CancelToast removes it immediately.

In General, Mod Notifications, turning Show Mod Notifications off clears active Toasts and rejects new submissions. See [Configuration](Configuration.md).

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Update a live progress toast in place, or fade it out early.
void RefreshProgressToast(crimson::App& app, CrimsonToastHandle handle, bool finished) {
    if (!handle) return;
    if (finished) {
        app.DismissToast(handle);
        return;
    }
    CrimsonToast next = CrimsonToastDefaults();
    next.style = CRIMSON_TOAST_PANEL;
    next.title = "Asset Scan";
    next.message = "Verifying archive checksums...";
    next.duration_ms = 5000;
    app.UpdateToast(handle, next);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void RefreshProgressToastLegacy(crimson::Mod& mod, CrimsonToastHandle handle, bool finished) {
    if (!handle) return;
    if (finished) {
        mod.DismissToast(handle);
        return;
    }
    CrimsonToast next = CrimsonToastDefaults();
    next.style = CRIMSON_TOAST_PANEL;
    next.title = "Asset Scan";
    next.message = "Verifying archive checksums...";
    next.duration_ms = 5000;
    mod.UpdateToast(handle, next);
}
```

#### C API

```c
void RefreshProgressToastC(const CrimsonModMenuApiV1* api, CrimsonToastHandle handle, int finished) {
    if (!api || !handle) return;
    if (finished) {
        if (CRIMSON_API_HAS(*api, dismiss_toast)) {
            api->dismiss_toast("example_mod", handle);
        }
        return;
    }
    if (CRIMSON_API_HAS(*api, update_toast)) {
        CrimsonToast next = CrimsonToastDefaults();
        next.style = CRIMSON_TOAST_PANEL;
        next.title = "Asset Scan";
        next.message = "Verifying archive checksums...";
        next.duration_ms = 5000;
        api->update_toast("example_mod", handle, &next);
    }
}
```

<!-- sdk-tabs:end -->

## Lifetime & thread responsibilities

Toast operations may run on ordinary threads, including host callbacks, while the host and mod registration remain valid. Never call them from DllMain. Coordinate shutdown with producers: stop or join workers first, unregister while mod callback state still exists, then release that state and the host reference.
