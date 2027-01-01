# Troubleshooting

## Player checks

| Symptom | Checks and next action |
| --- | --- |
| F5 has no visible effect | Check that the ASI loader loads CrimsonModMenu.asi, confirm the configured ToggleKey, and focus the game window |
| A mod is absent from the list | Confirm that its plugin loaded and that the mod supports registration with this menu |
| A setting returns after restarting | Use Save, then check the participating mod's configuration location and write access |
| A controller combination behaves differently | Review GamepadToggle and use canonical names such as Back and LeftShoulder |
| Prompts stay in controller style | Review ForceGamepadUI |
| A virtual keyboard appears while using a mouse | Review ForceVirtualKeyboard |
| A clickable controller panel is visible | Review VirtualGamepadOverlay |
| A file dialog shows fewer files | Review the extension filter supplied by the mod |
| Game appears as a font option in one mod only | Each mod enables that picker choice according to its font support |
| An overlay is hidden | Check its enabled state in overlay settings and any visibility option supplied by the mod |

## The menu does not appear

Crimson Mod Menu 2.2.4 uses [UI Hook](Rendering.md) automatically. Check that the game is running on Direct3D 12 and the ASI loader has loaded the correct version. If the menu still fails to appear, include the session log, game version and active graphics tools in your report.

## Frame rate on Wine and Proton

Enable Record performance diagnostics and compare the same view with the menu closed and open. Keep the game, Proton version, resolution and HDR settings fixed. A slow mod layer appears in its own diagnostics chart. The host chart covers menu and dialog rendering. Include both readings when reporting a slowdown. For drawing failures, check whether the mod reports missing drawing capabilities or uses one of the retired calls. Record the screen mode, HDR state and whether frame generation was active. The same comparison on Windows and Proton helps isolate platform-specific stalls. See [Drawing compatibility](Overlays.md#compatibility).

## Crash and freeze reports

Crimson Mod Menu writes in-process text diagnostic reports beside the session log without creating .dmp files or launching external helpers. Reports can cover the first severe exception observed, an unhandled exception, a stalled callback or a window hang, including exception details, x64 registers, resolved call stacks for active threads, loaded modules and Windows wait chains when available. A first-chance exception can be handled by the game and play can continue.

In General, open the diagnostics section and adjust Reports kept per type to keep between one and five reports per type across game sessions. The default is five. First-chance reports, unhandled exception reports, callback timeout reports, window hang reports, and per-session crash logs each have their own count. Older reports are removed at startup, after a capture, and when you lower the limit.

With Record performance diagnostics and Diagnostic Logging enabled, Crimson Mod Menu checks the game window from a background thread. After five seconds of consecutive missed responses it saves a window hang report beside the session log. The report lists the window thread ID, thread call stacks, the Windows wait chain when available, and the observed duration when the window responds again. Each separate incident has its own timestamp. A responsive window can still display a stalled frame, so this check only detects stalls in window message processing.

In General, choose Export support package to save a ZIP on your Desktop. It includes all .ini, .log and .logs files in the Crimson Mod Menu folder and its subfolders, with their relative paths preserved. Share the package with a trusted recipient since configurations and thread stacks can contain private data.

## Integration checks

| Symptom | Checks and next action |
| --- | --- |
| API query returns 0 | Request version 1 with writable storage at least sizeof(CrimsonModMenuApiV1), after the host is loaded |
| Registration returns 0 | Verify ABI 1, exact registration size, and a valid populated mod_id |
| Tabs appear empty | Check query return values, valid array pointers, counts, keys, and response storage lifetime |
| update_item returns 0 | Ensure the item exists in loaded content and supply a complete valid descriptor |
| Updated values change again after refresh | Return the intended current values from the mod's authoritative state |
| Save data covers only some tabs | Merge the loaded tab snapshot into the mod's complete configuration |
| A button performs its action twice | Assign the gameplay effect to one callback; activation, button, and value notifications can coexist |
| Editor focus fails in a HUD overlay | Place the editor within a custom menu page or row |
| Text retrieval reports a larger size | Allocate the returned byte count, including the terminator, then read again |
| A binding is cleared or rejected | Use a device appropriate value and check categories, allow codes, and deny codes |
| A new overlay request fails | Register the mod first and include CONTENT with a valid render callback |
| Dialog creation returns 0 | Check registration, populated message, and outstanding request capacity |
| Game font copy returns 0 | Keep a valid font meanwhile and retry with sufficient family capacity when font state is ready |
| A callback crashes during teardown | Review state ownership, active callbacks, render cleanup, and unload ordering in [Safety](Safety.md) |
| No menu, log, or hook appears at all | Crimson Mod Menu initializes only inside the game executable. Some ASI loaders also inject the modules into helper processes such as crash reporters, and the host stays dormant there by design, so look for the log of the game process rather than of a helper |
| A scan or hook fails to install | Verify pattern uniqueness, .pdata function boundaries, and inspect existing hooks via list_target_hooks, inspect_target_detour, and get_hook_diagnostics in [Hooks and Memory Scanning](Hooks-and-Scanning.md) |

## Useful diagnostic information

Record the product version, API version, participating mod version, relevant operation, return value, active input device, and a short reproduction sequence. Attach the newest host session log, CrimsonModMenu-crash.log, and the mod's latest log inside CrimsonModMenu\<mod_id>. For rendering issues, include display resolution and SDR or HDR mode. For persistence issues, include the setting key, the before and after values, and the point where Save was requested.
