# C++ Client and Helpers

The C++ API offers Client, Mod, and TextEditor in crimson::v1. The names crimson::Client, crimson::Mod, crimson::TextEditor, and crimson::LoadApi select the same v1 interface.

## Connection

LoadApi takes a CrimsonModMenuApiV1 reference and an optional host module handle. It returns true after validating a complete v1 table. A failed attempt clears its output and supports a later retry.

Client::Connect accepts an optional HMODULE. A connected Client exposes its table through Api and converts to true. Keep the Client alive longer than Mod objects that reference it.

| Client operation | Purpose |
| --- | --- |
| Connect(host) | Negotiate the API with the chosen or default host |
| Api() | Access the negotiated CrimsonModMenuApiV1 |
| HasHotkeys() | Check optional automatic hotkey support |
| HotkeyApi() | Access the negotiated CrimsonHotkeyApiV1 |
| HasAudio() | Check optional audio extension support |
| IsAudioAvailable() | Check current audio output readiness |
| AudioApi() | Access the negotiated CrimsonAudioApiV1 |
| PlaySound(sound, volume) | Request a catalogue sound by enum or event name, with volume defaulting to 1.0f |
| HasToasts() | Check optional toast export support |
| Toasts() | Access the resolved toast export pointers |
| RefreshMods() | Refresh the mod list metadata |
| IsMenuOpen() | Query menu visibility |
| DrawText(target, text, x, y, width, height, params) | Draw UTF 8 or wide text according to the overload |

## Mod

[Audio](Audio.md) documents native sounds and their playback lifetime. crimson::LoadAudioApi separately negotiates the optional audio extension; Client::Connect also queries it without requiring its availability.

Construct Mod with a Client reference and a stable identity string. Each method supplies that identity automatically.

| Operation | Parameters | Purpose |
| --- | --- | --- |
| Register | registration, optional | Set the ABI, structure size, and identity, then register |
| Unregister | None | Remove the registration explicitly |
| Refresh | tab, scope | Refresh the mod or a chosen tab |
| SetTabContent | tab, content | Replace or invalidate tab content |
| UpdateItem | tab, item, optional target_key | Replace a loaded item |
| SetSectionVisible | tab, section, visible | Change loaded section visibility |
| SetBindingFilter | tab, item, filter | Set or clear a binding policy |
| SetItemCallbacks | item, callbacks | Replace independent item handlers |
| ListenHotkey | id, binding, callback, optional user | Watch one binding |
| ListenHotkeys | id, bindings, count, callback, optional user | Watch keyboard and controller alternatives |
| ListenItemHotkey | id, tab, item, callback, optional user | Follow a binding setting automatically |
| SetHotkeyListener | id, descriptor | Replace the complete listener configuration |
| SetHotkeyEnabled | id, enabled | Pause or resume a listener |
| RemoveHotkeyListener | id | Remove a listener and synchronize with its callback |
| SetOverlay | layer, config | Create, update, or remove an overlay |
| OpenPage | page, callbacks, optional user | Open a custom page |
| ClosePage | None | Close this mod's page |
| GetVisibleItems | items, capacity, total | Query visible settings |
| ShowDialog | options | Return a dialog handle |
| CloseDialog | dialog | Cancel an owned dialog |
| ShowToast | text, optional severity, title, duration_ms, flags; or a CrimsonToast | Return a toast ID, or 0 |
| UpdateToast | toast_id, toast | Replace an owned toast's content |
| DismissToast | toast_id | Fade out or remove an owned toast |

Register and Unregister are explicit lifetime operations. Arrange Unregister before mod state is destroyed. Refresh with a populated tab and the default scope selects CRIMSON_REFRESH_TAB automatically.

[Toasts](Toasts.md) documents limits, rate limiting, and player settings. crimson::LoadToastApi separately resolves the optional toast exports; Client::Connect also resolves them without requiring them.

[Hotkey listeners](Hotkeys.md) documents binding syntax, event data, threading, and complete usage examples. LoadHotkeyApi separately queries the optional extension; Client::Connect also queries it without requiring its availability.

## TextEditor

Construct TextEditor with Client, initial text, max_bytes, and multiline. Defaults are empty text, 4096 bytes, and single line editing. The object owns its handle, supports moves, and releases the handle when destroyed.

Draw returns editor result flags. GetText returns an owned std::string. SetText replaces the content. Focus requests focus. DefaultStyle takes a Client and returns a populated CrimsonTextEditorStyle.

Construct, use, move with care, and destroy editors on the render callback thread while the host remains loaded. [Text](Text.md) describes the underlying semantics.

## Setting helpers

All helpers below belong to crimson. They produce API values or descriptors; the mod retains the storage referenced by descriptor pointers.

| Helper | Purpose and important defaults |
| --- | --- |
| Value | Create STRING, INT, FLOAT, BOOL, or COLOR from the corresponding argument |
| Item | Create a descriptor from kind, key, title, and optional value |
| RequiresRestart(item, required = true) | Return a descriptor with the restart notice property set; see [Settings](Settings.md#settings-that-require-a-restart) |
| Toggle | Boolean setting |
| Slider | Floating slider, default step 0.05 and format %.2f |
| IntSlider | Integer slider, default step 1 and format %d |
| Number | Numeric editor with range, step, is_int, and optional format |
| Dropdown | Option selection from a fixed array of labels |
| EnumButton | Option selection with an action label, default Apply |
| Button | Action row, default label Run |
| Text | Single line setting, default capacity 64 |
| MultilineText | Multiline setting, default capacity 512 |
| Date | Date string, default 2026-01-01 |
| Time | Time string, default 12:00:00 |
| Keybind | Keyboard assignment, default empty |
| GamepadBind | Controller assignment, default empty |
| Color | RGBA setting |
| LongText | Descriptive row |
| CustomRow | Custom content, default height 64 and display-only; pass true as the final focusable argument for input |
| EmptyRow | Activation or spacing row |
| ReorderItem | Enabled value plus order index and total |

Use Item followed by explicit constraints for additional controls such as tables, file paths, fonts, and ranges. Helpers initialize default_value and current_value from the supplied initial value; update current_value when the saved state differs.

## Binding and range helpers

| Helper | Purpose |
| --- | --- |
| Binding | Stores gamepad, code, and modifiers |
| ParseBinding | Parse text into Binding, with a gamepad selector |
| SerializeBinding | Produce a readable binding string |
| PadButtons | Convert XINPUT_GAMEPAD input into the supported button and trigger mask |
| Matches | Compare a parsed binding with current modifiers, key state, and controller buttons |
| FormatRangeValue | Produce the low,high range string |
| ParseRangeValue | Read the two endpoints from a range string |

Keep strings returned by formatting or serialization alive while a descriptor points to their contents. [Safety](Safety.md) gives examples of ownership and thread mistakes to avoid.
