# Callback timeouts & fault recovery

The menu monitors the elapsed time of callbacks it invokes. The default limit is 2000 milliseconds per call. Configure Safety, CallbackTimeoutMs in CrimsonModMenu.ini, then restart the game. Values from 100 through 60000 are accepted; 0 disables monitoring. Invalid values use the default.

## Observable behavior

| Situation | Result |
| --- | --- |
| A callback completes within the limit | Normal callback behavior continues |
| A callback reaches the limit while still running | A session log entry identifies the mod, callback, thread, elapsed time, and limit; subsequent callbacks for that mod are skipped |
| A timed out query or input callback eventually returns | The result is treated as unsuccessful |
| A save callback times out or is skipped after a timeout | Saving reports failure and the pending changes state remains |
| The same mod registers again during the session | Its callbacks remain disabled |
| The player re-enables the mod on the [Diagnostics](Diagnostics.md) page after the slow call returned | The mod receives callbacks again |
| The game restarts | The mod can receive callbacks again |

The limit applies to metadata and settings queries, settings events, item handlers, custom rows, custom pages, overlay drawing, and dialog results. Detection checks active callbacks approximately every 50 milliseconds and checks elapsed time when a callback returns. Scheduling delays can increase detection latency. Callbacks continue to run on their original calling thread.

A running callback must return on its own. An infinite loop or blocked operation can keep its calling thread stalled after the timeout is reported. Already running callbacks can still change mod or game state. Callback results and side effects completed before a timeout are separate from the decision to skip future calls.

## Recover from a timeout

1. Open the [Diagnostics](Diagnostics.md) tab or the latest CrimsonModMenu session log and find the Mod callback timeout entry.
2. Identify the mod and callback named in that entry. If the game remains stalled, close it before continuing.
3. Update or disable the affected mod, then restart the game. A larger timeout is appropriate only when the mod performs a known finite operation that legitimately needs more time.
4. Reproduce the action and check the next session log. For a mod you maintain, move lengthy work out of drawing and input callbacks and keep callback data valid for its documented lifetime.

## Other faults

Exception handling at a menu callback boundary can report failures and provide fallback results. Faults in a mod's own hooks or worker tasks occur outside that boundary. Crash diagnostics report such faults and allow normal exception processing to continue. A callback timeout cannot repair memory corruption or prevent a fault that appears later.

See [Configuration](Configuration.md) for the complete host configuration and [Registration](Registration.md) for callback lifetime requirements.
