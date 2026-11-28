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

## Useful diagnostic information

Record the product version, API version, participating mod version, relevant operation, return value, active input device, and a short reproduction sequence. For rendering issues, include display resolution and SDR or HDR mode. For persistence issues, include the setting key, the before and after values, and the point where Save was requested.
