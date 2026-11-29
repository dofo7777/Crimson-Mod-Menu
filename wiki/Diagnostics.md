# Diagnostics

The Diagnostics tab of the Crimson Mod Menu entry shows the health of every registered mod during the current game session. It collects what was previously visible only in the session log: callback timeouts, exceptions caught at callback boundaries, and how long callbacks take.

Open the menu, select Crimson Mod Menu in the mod list, and switch to the Diagnostics tab.

## Overview section

| Row | Content |
| --- | --- |
| Introduction | What the page measures, the active callback timeout (or Off), and how many mods are OK, have caught exceptions, or are disabled |
| Copy Report | Copies a plain-text report of all mods to the clipboard |
| Refresh | Reloads the counters on demand |

The page refreshes by itself within about five seconds after a timeout, a caught exception, a re-enable, or the return of a call that had timed out. Call counts and durations change with every call and are reloaded when the page is refreshed or reopened.

## Per-mod sections

Each registered mod, including the menu itself, has its own section.

| Row | Content |
| --- | --- |
| Status | OK (green), Exceptions caught (yellow), Disabled after timeout (red), or Disabled, call still running (red) |
| Details | Version, author, registration ABI version, module path, number of overlay layers and hotkey listeners, total calls, average and slowest call duration, and the last error with its local time |
| Callback table | One row per callback kind that was called: calls, timeouts, exceptions, average and slowest duration in milliseconds |
| Re-enable Callbacks | Shown only for a mod that was disabled after a timeout and whose slow call has returned |
| Waiting note | Shown instead of the button while the timed-out call is still running, with its elapsed time |

The last error is either a timeout with the elapsed time of the call, or a caught exception with its SEH code, for example 0xC0000005 EXCEPTION_ACCESS_VIOLATION. Counters cover the current session and reset when the game restarts.

## Re-enabling a mod

A mod that reaches the [callback timeout](Callback-Timeouts.md) receives no further callbacks. The Re-enable Callbacks button lets the player call it again without restarting the game.

| Rule | Behavior |
| --- | --- |
| The timed-out call is still running | No button is offered, and a request to re-enable is refused |
| The call has returned | The button is offered; pressing it opens a confirmation prompt that explains the risk |
| Confirmed | The mod's callbacks run again; its name and tabs are reloaded on next display |
| The mod times out again | It is disabled again and the timeout counter increases |

Re-enabling does not fix the cause of the timeout. If the mod blocks again, the menu or the game can freeze until the call returns. Re-enabling is appropriate after a one-off stall, such as a slow disk access; for repeated timeouts, update or remove the mod.

## Diagnostic report

The report is plain English text regardless of the menu language, so mod authors can read it. It contains the host version, the time it was generated, the callback timeout, and for each mod its state, version, author, ABI version, module path, overlay and hotkey counts, call statistics, last error, and a per-callback breakdown. Paste it into a bug report together with the session log.

Exceptions are counted only at the menu's callback boundaries. Faults in a mod's own hooks or worker threads do not appear here; see [Troubleshooting](Troubleshooting.md) and the crash diagnostics in the session log for those.
