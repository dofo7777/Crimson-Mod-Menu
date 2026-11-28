# Safe API Integration

An in process mod shares the game's address space and threads. A stale pointer, invalid ABI call, or teardown race can crash the game. A blocking callback can interrupt frame delivery. The following cases deserve explicit attention when implementing an integration.

## Callback data lifetime

Returning pointers to local arrays or a temporary string creates dangling pointers as the callback returns. Copying a CrimsonModConfigEntry also copies its string pointers, so a shallow copy remains borrowed data.

Use persistent or thread local response storage for query callbacks. For queued work, copy keys and string values into owned strings before returning from the event callback.

This conversion creates an owned save record. Call it while the callback arguments are valid, then put the result into a synchronized worker queue.

```cpp
#include <string>

struct OwnedEntry {
    std::string tab;
    std::string item;
    CrimsonSettingValue value{};
    std::string text;
};

OwnedEntry CopyEntry(const CrimsonModConfigEntry& entry) {
    OwnedEntry owned;
    owned.tab = entry.tab_key ? entry.tab_key : "";
    owned.item = entry.item_key ? entry.item_key : "";
    owned.value = entry.value;
    if (entry.value.type == CRIMSON_VALUE_STRING) {
        owned.text = entry.value.str_val ? entry.value.str_val : "";
        owned.value.str_val = nullptr;
    }
    return owned;
}
```

For a STRING record, the worker reads OwnedEntry.text. This design remains valid when the record moves within a container.

## Unload races

unregister_mod removes future registration access and associated state. A callback already dispatched can still be active. Immediately destroying user_data or unloading its module can turn that callback into a use after free.

Use a lifecycle coordinator that retains the module and callback state through in flight work. Stop new producers, close interactive features while their exit callbacks are available, destroy editors on the render thread, unregister, and release state after a callback completion barrier. Join workers before module unload.

A delay of a fixed number of milliseconds is an unreliable substitute for completion. The public API provides registration removal rather than a callback draining operation. A loader without an established completion barrier can retain the mod module and callback state for the remaining host lifetime.

## Callback timeouts

The host can detect a callback that exceeds its configured time limit and disable subsequent callbacks for that mod during the session. The callback already executing still owns its thread until it returns. A time limit therefore provides detection and containment of future calls; cooperative completion remains the mod's responsibility.

Keep work bounded, move lengthy operations onto workers, and provide worker cancellation where appropriate. A blocked renderer can remain blocked after a timeout. [Callback timeouts](Callback-Timeouts.md) describes the observable behavior and recovery steps.

## Loader callbacks

Registration, thread joins, graphics setup, and blocking work inside DllMain can deadlock under the Windows loader lock. Schedule integration work through the mod's ordinary initialization and lifecycle paths after loader callbacks complete.

## Render thread requirements

Creating, reading, drawing, focusing, or destroying a text editor from a worker races the editor's render state. Keep the complete editor lifecycle in host render callbacks. Workers can send owned requests to that thread.

Retaining a frame's render target for later drawing risks using an expired target or the wrong thread. Draw inside the callback that supplied it. Restore any transform, clipping, or other target state changed by custom drawing.

Disk writes, network requests, and waiting for workers inside render or input callbacks can stall the game. Copy the necessary data and queue the longer operation.

## Concurrent state

An atomic flag protects that flag. It does not make an adjacent std::string, vector, or descriptor thread safe. Use a mutex around complete shared state or publish immutable owned snapshots.

Keep locks brief and release mod locks before calling back into the host when another callback could need the same lock. A thread waiting for a renderer while holding a renderer dependent mutex creates a deadlock risk.

## ABI and function pointer validation

Calling a table after failed negotiation, using a mismatched layout, or retaining it after host unload can jump through invalid addresses. Request the exact version, verify the result, version, and structure size, then validate every operation you use. Standard Windows x64 alignment is part of the contract.

Use the declared callback signatures and calling convention. A cast that hides a different parameter list can corrupt arguments or execution state. The C++ Client validates the complete v1 table during connection.

## Exceptions at callback boundaries

Keep C++ exceptions inside the mod. An allocation, filesystem operation, or custom handler can throw even when its ordinary result is Boolean. A catch boundary can record an owned error indicator and return an appropriate API result.

```cpp
#include <atomic>

template<class Operation>
int GuardQuery(std::atomic<bool>& failed, Operation&& operation) noexcept {
    try {
        return operation();
    } catch (...) {
        failed.store(true);
        return 0;
    }
}

template<class Operation>
void GuardEvent(std::atomic<bool>& failed, Operation&& operation) noexcept {
    try {
        operation();
    } catch (...) {
        failed.store(true);
    }
}
```

Apply this pattern to the body of each callback that invokes fallible C++ operations. Report the failure later through a stable diagnostic path. Exception containment complements valid pointers, synchronization, and correct resource ownership.

## Persistence and file operations

Treat a file picker result as a selected destination. The mod still validates the complete path and performs the actual operation. A destination can change between selection and writing, so check access and replacement policy when opening it.

Truncating a path can select a different destination. Use the complete validated path and adequate capacity. A direct partial write to the only copy of a configuration can destroy the last valid configuration. Write a temporary file in the same directory, check all write results, then replace the destination after success. Keep a backup when the mod's data warrants recovery.

Saving only the supplied loaded tab entries as the entire configuration can discard settings from other tabs. Merge entries into complete owned state before persistence. A void save callback is a request boundary; the mod reports its own write result.

## COM and text ownership

A borrowed render context collection belongs to the callback. A collection returned by CrimsonModMenu_CopyGameFont carries a reference owned by the caller. Releasing a borrowed pointer can invalidate the host's resource; omitting the release of an owned reference leaks resources.

Pair each owned reference with one release and destroy related text formats before host teardown. Preserve the prior valid font until a replacement copy succeeds.

## Duplicate side effects

One button can generate activation, a button callback, an independent item callback, and a NONE value notification. Performing the same file write or gameplay action in several of them duplicates the effect. Assign the effect to one handler and use the remaining notifications for distinct purposes.

## Validation checklist

1. Connect after host loading and retry failed negotiation safely.
2. Exercise query callbacks repeatedly, including language changes and content refreshes.
3. Save after visiting only one tab and confirm other settings remain intact.
4. Test write failure and the player's retry path.
5. Open and close editors and dialogs while background work completes.
6. Exercise teardown during an active render callback with the lifecycle coordinator retaining state.
7. Verify every owned handle and COM reference is released on its required thread.
