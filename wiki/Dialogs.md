# Dialogs

Dialogs present a message and two choices independently of whether the settings menu is open. A mod can request a dialog from a worker and receive the result on the render thread.

## show_dialog

show_dialog takes mod_id and a CrimsonDialogOptions pointer. It returns a CrimsonDialogHandle. A positive handle identifies an accepted request; 0 indicates an invalid owner, an empty message, or exhausted dialog capacity.

The host supports up to 64 outstanding requests and pending results in total. Requests are presented in queue order.

| CrimsonDialogOptions field | Meaning |
| --- | --- |
| title | Optional dialog title |
| message | Required populated message |
| yes_text | Optional affirmative button label |
| no_text | Optional alternative button label |
| yes_hold_ms | Hold duration for the affirmative button, in milliseconds |
| no_hold_ms | Hold duration for the alternative button, in milliseconds |
| on_result | CrimsonDialogResultFn callback |
| user_data | State passed to the result callback |

Strings are copied when the request is accepted. Keep the callback and user_data valid until completion or owner cleanup. Empty button labels use the host's localized labels.

## Hold behavior

A duration of zero selects ordinary click behavior. A positive duration requires holding the corresponding action for that many milliseconds. Keyboard, mouse, and gamepad input support this behavior. Esc and controller B use the alternative button's duration.

For example, an operation that replaces a saved profile can use yes_text Replace, no_text Keep, yes_hold_ms 1000, and no_hold_ms 0.

## Results

CrimsonDialogResultFn receives dialog, result, and user_data. The host dispatches the result once on the render thread while the owner remains registered.

| Result | Value | Meaning |
| --- | --- | --- |
| CRIMSON_DIALOG_YES | 1 | Affirmative choice |
| CRIMSON_DIALOG_NO | 2 | Alternative choice |
| CRIMSON_DIALOG_CANCELLED | 3 | Programmatic cancellation |

Keep the result callback brief. Copy the decision into mod state or queue longer work for a worker.

## close_dialog

close_dialog accepts mod_id and dialog. It returns 1 when an outstanding request belonging to that owner is cancelled, otherwise 0. Cancellation queues CRIMSON_DIALOG_CANCELLED for render thread delivery.

Removing a mod also clears its dialog requests and queued results. Complete callback dependent cleanup while the owner remains registered.

## Choosing a dialog API

Use a BUTTON item's confirm_message for confirmation attached to a settings action. Use show_dialog for requests triggered elsewhere, such as a background operation finishing or a mod shortcut opening a choice.

See [Examples](Examples.md) for a dialog with hold confirmation and an owned result flag.
