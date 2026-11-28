# Mod Author Examples

These C++ examples use the public v1 API declarations. Make CrimsonModMenuApiV1 and the associated API types available to the compilation unit. The examples use C++20 and Windows x64. Standard platform includes are shown where needed.

## What the mod author implements

| Responsibility | Required work |
| --- | --- |
| Initialization | Wait for the host, negotiate v1, load saved settings, and register |
| Identity | Choose a stable mod_id and supply display metadata |
| Content | Return valid tabs, sections, items, and localized text with stable storage |
| Gameplay | Read the mod's settings and apply them to the actual feature |
| Persistence | Own the complete configuration, merge save entries, write it, and report failures |
| Reset | Restore the intended defaults and update gameplay state |
| Optional features | Register the callbacks needed for pages, rows, overlays, dialogs, or editors |
| Concurrency | Protect shared data and keep drawing and editor work on the render thread |
| Teardown | Stop new work, release render resources, unregister, finish callbacks, and join workers |

The menu handles presentation and interaction. The mod owns the feature represented by each setting.

## Example 1. Settings with configuration loading and saving

This class exposes an enable toggle and an integer scale. It loads a configuration, applies setting changes to owned state, restores defaults, and saves through a worker. The gameplay integration reads ReadSettings and applies enabled and scale to its own feature.

Start accepts an absolute path in an existing writable directory, such as the mod's configuration directory. Call Start from ordinary initialization after module loading. A false result allows a later connection attempt. The two teardown methods separate registration removal from final callback lifetime coordination.

```cpp
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

class ExampleSettingsMod {
public:
    struct Settings {
        bool enabled = true;
        int scale = 100;
    };

    bool Start(const std::wstring& absolute_config_path) {
        if (worker_.joinable() ||
            !std::filesystem::path(absolute_config_path).is_absolute()) return false;
        HMODULE host = GetModuleHandleW(L"CrimsonModMenu.asi");
        if (!host) return false;
        auto query = reinterpret_cast<CrimsonModMenuGetApiFn>(
            GetProcAddress(host, "CrimsonModMenu_GetApi"));
        if (!query) return false;
        CrimsonModMenuApiV1 candidate{};
        if (!query(1, &candidate, sizeof(candidate)) ||
            candidate.api_version != 1 ||
            candidate.struct_size != sizeof(candidate) ||
            !candidate.register_mod || !candidate.unregister_mod) return false;
        api_ = candidate;
        config_path_ = absolute_config_path;
        working_.enabled = GetPrivateProfileIntW(
            L"Settings", L"Enabled", 1, config_path_.c_str()) != 0;
        working_.scale = std::clamp(static_cast<int>(GetPrivateProfileIntW(
            L"Settings", L"Scale", 100, config_path_.c_str())), 25, 200);
        stopping_ = false;
        save_pending_ = false;
        worker_ = std::thread([this] { SaveWorker(); });

        CrimsonModRegistration reg{};
        reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        reg.struct_size = sizeof(reg);
        reg.mod_id = "example_settings";
        reg.fallback_name = "Example Settings";
        reg.mod_version = "1.0.0";
        reg.mod_author = "Example Author";
        reg.user_data = this;
        reg.get_mod_info = GetInfo;
        reg.get_tabs = GetTabs;
        reg.get_tab_content = GetContent;
        reg.on_setting_changed = Changed;
        reg.reset_defaults = Reset;
        reg.on_save_config = Save;
        registered_ = api_.register_mod(&reg) != 0;
        if (!registered_) FinishStopAfterCallbacksComplete();
        return registered_;
    }

    Settings ReadSettings() const {
        std::lock_guard lock(state_mutex_);
        return working_;
    }

    DWORD LastSaveError() const { return last_save_error_.load(); }

    void BeginStop() {
        if (registered_) {
            api_.unregister_mod("example_settings");
            registered_ = false;
        }
    }

    void FinishStopAfterCallbacksComplete() {
        {
            std::lock_guard lock(save_mutex_);
            stopping_ = true;
        }
        save_wake_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

private:
    static CrimsonSettingValue Boolean(bool value) {
        CrimsonSettingValue result{};
        result.type = CRIMSON_VALUE_BOOL;
        result.bool_val = value ? 1 : 0;
        return result;
    }

    static CrimsonSettingValue Integer(int value) {
        CrimsonSettingValue result{};
        result.type = CRIMSON_VALUE_INT;
        result.int_val = value;
        return result;
    }

    static int GetInfo(const char*, CrimsonModInfo* out, void*) {
        if (!out) return 0;
        *out = {"Example Settings", "A toggle and scale for an example feature."};
        return 1;
    }

    static int GetTabs(const char*, CrimsonModTabList* out, void*) {
        static const CrimsonModTabDescriptor tabs[] = {{"General", "General"}};
        if (!out) return 0;
        *out = {tabs, 1};
        return 1;
    }

    static int GetContent(const char* tab, const char*,
                          CrimsonModTabContent* out, void* user) {
        if (!tab || !out || std::strcmp(tab, "General") != 0) return 0;
        auto& self = *static_cast<ExampleSettingsMod*>(user);
        const auto state = self.ReadSettings();
        thread_local CrimsonModSettingItem items[2];
        thread_local CrimsonModSection section;
        items[0] = {};
        items[0].key = "Enabled";
        items[0].title = "Enable feature";
        items[0].control_type = CRIMSON_CONTROL_TOGGLE;
        items[0].default_value = Boolean(true);
        items[0].current_value = Boolean(state.enabled);
        items[1] = {};
        items[1].key = "Scale";
        items[1].title = "Scale";
        items[1].control_type = CRIMSON_CONTROL_SLIDER;
        items[1].default_value = Integer(100);
        items[1].current_value = Integer(state.scale);
        items[1].constraints.min_value = 25;
        items[1].constraints.max_value = 200;
        items[1].constraints.step = 5;
        items[1].constraints.is_integer = 1;
        items[1].constraints.value_format = "%d%%";
        section = {};
        section.key = "Feature";
        section.title = "Feature";
        section.items = items;
        section.item_count = 2;
        *out = {&section, 1};
        return 1;
    }

    static void Apply(Settings& state, const char* key,
                      const CrimsonSettingValue& value) {
        if (!key) return;
        if (std::strcmp(key, "Enabled") == 0 && value.type == CRIMSON_VALUE_BOOL)
            state.enabled = value.bool_val != 0;
        if (std::strcmp(key, "Scale") == 0 && value.type == CRIMSON_VALUE_INT)
            state.scale = std::clamp(value.int_val, 25, 200);
    }

    static void Changed(const char* tab, const char* key,
                        const CrimsonSettingValue* value, void* user) {
        if (!tab || !value || std::strcmp(tab, "General") != 0) return;
        auto& self = *static_cast<ExampleSettingsMod*>(user);
        std::lock_guard lock(self.state_mutex_);
        Apply(self.working_, key, *value);
    }

    static void Reset(const char* tab, void* user) {
        if (tab && std::strcmp(tab, "General") != 0) return;
        auto& self = *static_cast<ExampleSettingsMod*>(user);
        std::lock_guard lock(self.state_mutex_);
        self.working_ = {};
    }

    static void Save(const CrimsonModConfigEntry* entries,
                     uint32_t count, void* user) {
        auto& self = *static_cast<ExampleSettingsMod*>(user);
        Settings snapshot;
        {
            std::lock_guard lock(self.state_mutex_);
            for (uint32_t i = 0; entries && i < count; ++i) {
                if (entries[i].tab_key &&
                    std::strcmp(entries[i].tab_key, "General") == 0)
                    Apply(self.working_, entries[i].item_key, entries[i].value);
            }
            snapshot = self.working_;
        }
        {
            std::lock_guard lock(self.save_mutex_);
            self.pending_ = snapshot;
            self.save_pending_ = true;
        }
        self.save_wake_.notify_one();
    }

    DWORD WriteSettings(const Settings& state) {
        const auto temporary = config_path_ + L".pending";
        const auto scale = std::to_wstring(state.scale);
        const auto error = [] {
            const DWORD code = GetLastError();
            return code ? code : DWORD{ERROR_WRITE_FAULT};
        };
        if (!WritePrivateProfileStringW(L"Settings", L"Enabled",
            state.enabled ? L"1" : L"0", temporary.c_str())) return error();
        if (!WritePrivateProfileStringW(L"Settings", L"Scale",
            scale.c_str(), temporary.c_str())) return error();
        if (!WritePrivateProfileStringW(nullptr, nullptr, nullptr,
            temporary.c_str())) return error();
        if (!MoveFileExW(temporary.c_str(), config_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return error();
        return ERROR_SUCCESS;
    }

    void SaveWorker() {
        for (;;) {
            Settings snapshot;
            {
                std::unique_lock lock(save_mutex_);
                save_wake_.wait(lock, [this] { return stopping_ || save_pending_; });
                if (!save_pending_ && stopping_) return;
                snapshot = pending_;
                save_pending_ = false;
            }
            try {
                last_save_error_.store(WriteSettings(snapshot));
            } catch (...) {
                last_save_error_.store(ERROR_UNHANDLED_EXCEPTION);
            }
        }
    }

    CrimsonModMenuApiV1 api_{};
    bool registered_ = false;
    mutable std::mutex state_mutex_;
    Settings working_;
    std::wstring config_path_;
    std::mutex save_mutex_;
    std::condition_variable save_wake_;
    Settings pending_;
    bool save_pending_ = false;
    bool stopping_ = false;
    std::thread worker_;
    std::atomic<DWORD> last_save_error_{ERROR_SUCCESS};
};
```

Retain the class instance through registration and all active callbacks. Gameplay reads a copy from ReadSettings and uses enabled to gate its feature and scale to size it. LastSaveError exposes the most recent persistence result; surface a failing result through your mod's status view or dialog, and allow the player to retry Save.

For teardown, first stop the mod's other producers and call BeginStop while the host is alive. Keep the instance and module alive until callbacks already dispatched by the host have returned. Then call FinishStopAfterCallbacksComplete from an ordinary worker or lifecycle thread. It drains the pending save and joins the worker. Your mod loader or lifecycle coordinator supplies the callback completion barrier. unregister_mod alone supplies registration removal, not a completion barrier. See [Safety](Safety.md).

The example maintains live working values. A product that offers rollback on Discard should also maintain committed values and define when queries restore them. For localization, replace the fixed display strings with stable strings selected from lang_code.

## Example 2. Overlay drawing and visibility

Register the owner first. Keep HudState alive while the layer exists and through any active render callback. Call SetHud with a negotiated table. Set enabled through its atomic when the mod's own setting changes.

```cpp
struct HudState {
    CrimsonModMenuApiV1 api{};
    std::atomic<bool> enabled{true};
};

void DrawHud(const char*, const CrimsonOverlayRenderContext* ctx, void* user) {
    auto& state = *static_cast<HudState*>(user);
    if (!ctx || !state.enabled.load()) return;
    CrimsonColorRGBA color{255, 255, 255, 255};
    CrimsonDrawTextParams style{};
    style.font_size = 22;
    style.color = &color;
    style.shadowed = 1;
    state.api.draw_text_utf8(ctx->d2d1_render_target, "Example HUD ready",
                            32, 32, 400, 48, &style);
}

bool SetHud(const CrimsonModMenuApiV1& api, const char* mod_id, HudState& state) {
    state.api = api;
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_ALL;
    layer.display_name = "Example HUD";
    layer.on_render = DrawHud;
    layer.user_data = &state;
    layer.z_order = 10;
    layer.enabled = 1;
    return api.set_overlay_layer(mod_id, "example_hud", &layer) != 0;
}

bool SetHudVisible(const CrimsonModMenuApiV1& api, const char* mod_id, bool shown) {
    CrimsonOverlayLayer patch{};
    patch.fields = CRIMSON_OVERLAY_ENABLED;
    patch.enabled = shown ? 1 : 0;
    return api.set_overlay_layer(mod_id, "example_hud", &patch) != 0;
}

void RemoveHud(const CrimsonModMenuApiV1& api, const char* mod_id) {
    api.set_overlay_layer(mod_id, "example_hud", nullptr);
}
```

The caller checks the function table before registering the layer. Initialize state.api once before drawing begins. RemoveHud starts layer cleanup; retain HudState until active drawing has finished.

## Example 3. A custom page with an editor

This page stores text in an owned std::string. Entry creates the editor, rendering commits confirmed text, and exit destroys the editor. Call OpenNotes for a registered owner and retain NotesPage until its exit callback and any active callback have completed.

```cpp
struct NotesPage {
    CrimsonModMenuApiV1 api{};
    CrimsonTextEditorHandle editor = 0;
    std::string committed = "Write a note.";
    std::atomic<bool> exited{true};
};

void NotesEnter(const char*, void* user) {
    auto& page = *static_cast<NotesPage*>(user);
    page.exited.store(false);
    page.editor = page.api.create_text_editor(page.committed.c_str(), 4096, 1);
    if (page.editor) page.api.focus_text_editor(page.editor);
}

void NotesRender(const char*, const CrimsonCustomRenderContext* ctx, void* user) {
    auto& page = *static_cast<NotesPage*>(user);
    if (!ctx || !page.editor) return;
    CrimsonTextEditorStyle style{};
    page.api.default_text_editor_style(&style);
    const uint32_t result = page.api.draw_text_editor(page.editor,
        ctx->d2d1_render_target, ctx->left, ctx->top,
        ctx->right - ctx->left, ctx->bottom - ctx->top, &style);
    if (result & CRIMSON_EDITOR_COMMITTED) {
        const uint32_t size = page.api.get_text_editor_text(page.editor, nullptr, 0);
        if (size) {
            std::string text(size, '\0');
            if (page.api.get_text_editor_text(page.editor, text.data(), size) == size) {
                text.pop_back();
                page.committed = std::move(text);
            }
        }
    }
}

void NotesExit(const char*, void* user) {
    auto& page = *static_cast<NotesPage*>(user);
    if (page.editor) page.api.destroy_text_editor(page.editor);
    page.editor = 0;
    page.exited.store(true);
}

bool OpenNotes(const CrimsonModMenuApiV1& api, const char* mod_id, NotesPage& page) {
    page.api = api;
    page.exited.store(false);
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_enter = NotesEnter;
    callbacks.on_render = NotesRender;
    callbacks.on_exit = NotesExit;
    const bool accepted = api.open_custom_page(mod_id, "notes", &callbacks, &page) != 0;
    if (!accepted) page.exited.store(true);
    return accepted;
}
```

Request close_custom_page while the owner is registered so normal exit can release the editor. Keep committed access on the render thread, or copy it through synchronized mod state for another thread. Queue persistence of the confirmed text using the ownership pattern from Example 1. The exited flag reports callback progress; the lifecycle coordinator still owns the final callback completion barrier. An accepted page request can also be superseded before entry, so track pending requests as part of that coordinator.

## Example 4. A confirmation dialog

The result callback sets an owned flag. A worker can consume that flag to perform the actual operation. Keep ConfirmationState alive through result delivery.

```cpp
struct ConfirmationState {
    std::atomic<bool> replace_requested{false};
    std::atomic<int> last_result{0};
};

void ConfirmResult(CrimsonDialogHandle, CrimsonDialogResult result, void* user) {
    auto& state = *static_cast<ConfirmationState*>(user);
    state.last_result.store(static_cast<int>(result));
    if (result == CRIMSON_DIALOG_YES) state.replace_requested.store(true);
}

CrimsonDialogHandle AskToReplace(const CrimsonModMenuApiV1& api,
                                const char* mod_id, ConfirmationState& state) {
    CrimsonDialogOptions options{};
    options.title = "Replace profile";
    options.message = "Replace the selected profile with the current settings?";
    options.yes_text = "Replace";
    options.no_text = "Keep";
    options.yes_hold_ms = 1000;
    options.on_result = ConfirmResult;
    options.user_data = &state;
    return api.show_dialog(mod_id, &options);
}
```

Check the returned handle. A value of zero means the request was rejected. Consume replace_requested with exchange(false) on the worker when implementing a single pending operation. Use a queue keyed by dialog handle when several independent confirmations can be active.

## Example 5. Additional control descriptors

These helpers return populated settings. The label arrays have static lifetime. Supply current_value from saved mod state before returning them in a tab.

```cpp
CrimsonModSettingItem MakeFontSetting() {
    static const char* options[] = {"Game"};
    CrimsonModSettingItem item{};
    item.key = "Font";
    item.title = "Overlay font";
    item.control_type = CRIMSON_CONTROL_FONT;
    item.default_value.type = CRIMSON_VALUE_STRING;
    item.default_value.str_val = "Auto";
    item.current_value = item.default_value;
    item.constraints.options = options;
    item.constraints.option_count = 1;
    item.constraints.max_length = 255;
    return item;
}

CrimsonModSettingItem MakeExportSetting() {
    CrimsonModSettingItem item{};
    item.key = "ExportPath";
    item.title = "Export destination";
    item.control_type = CRIMSON_CONTROL_FILE_PATH;
    item.default_value.type = CRIMSON_VALUE_STRING;
    item.default_value.str_val = "";
    item.current_value = item.default_value;
    item.constraints.file_dialog_mode = CRIMSON_FILE_SAVE;
    item.constraints.confirm_overwrite = 1;
    item.constraints.file_filter = ".json";
    item.constraints.max_length = 4094;
    return item;
}

CrimsonModSettingItem MakeExportButton() {
    CrimsonModSettingItem item{};
    item.key = "Export";
    item.title = "Export profile";
    item.control_type = CRIMSON_CONTROL_BUTTON;
    item.constraints.button_text = "Export";
    item.constraints.confirm_message = "Export the current profile?";
    return item;
}
```

The author handles Font and ExportPath in on_setting_changed, copies their strings into owned configuration, and handles Export once in on_button_clicked. The file control selects a path; the button queues the actual write. Revalidate the destination immediately before writing.

## Example 6. Game font ownership

Use this object on one thread with a loaded host. Connect resolves the optional exports. Refresh retains the previous font until a replacement succeeds. A successful copy owns one collection reference, released by Reset or destruction.

```cpp
#include <dwrite.h>
#include <limits>

class GameFont {
public:
    GameFont() = default;
    GameFont(const GameFont&) = delete;
    GameFont& operator=(const GameFont&) = delete;
    ~GameFont() { Reset(); }

    bool Connect(HMODULE host) {
        if (!host) return false;
        copy_ = reinterpret_cast<CrimsonModMenuCopyGameFontFn>(
            GetProcAddress(host, "CrimsonModMenu_CopyGameFont"));
        revision_ = reinterpret_cast<CrimsonModMenuGameFontRevisionFn>(
            GetProcAddress(host, "CrimsonModMenu_GameFontRevision"));
        return copy_ && revision_;
    }

    bool Refresh() {
        if (!copy_ || !revision_) return false;
        const uint64_t next = revision_();
        if (collection_ && next == observed_) return true;
        wchar_t family[256]{};
        void* copied = nullptr;
        if (!copy_(family, 256, &copied)) return false;
        if (collection_) collection_->Release();
        collection_ = static_cast<IDWriteFontCollection*>(copied);
        family_ = family;
        observed_ = next;
        return true;
    }

    void Reset() {
        if (collection_) collection_->Release();
        collection_ = nullptr;
        family_.clear();
        observed_ = (std::numeric_limits<uint64_t>::max)();
    }

    IDWriteFontCollection* Collection() const { return collection_; }
    const wchar_t* Family() const { return family_.c_str(); }

private:
    CrimsonModMenuCopyGameFontFn copy_ = nullptr;
    CrimsonModMenuGameFontRevisionFn revision_ = nullptr;
    uint64_t observed_ = (std::numeric_limits<uint64_t>::max)();
    IDWriteFontCollection* collection_ = nullptr;
    std::wstring family_;
};
```

Use Collection and Family when creating a DirectWrite format, then retain that format according to its own COM lifetime. Release formats and reset GameFont before host unload. A family capacity of 256 is the example's allocation choice; an integration can use a larger buffer as needed.

## Example 7. Restrict a shortcut to selected function keys

This policy accepts F6 and F7 as the main keyboard key. Modifier combinations remain available for those main keys. Register the owner first, then apply the policy to the Shortcut item in the General tab.

```cpp
bool ConfigureShortcut(const CrimsonModMenuApiV1& api, const char* mod_id) {
    const uint32_t allowed[] = {VK_F6, VK_F7};
    CrimsonBindingFilter filter{};
    filter.struct_size = sizeof(filter);
    filter.categories = CRIMSON_BIND_FUNCTION;
    filter.allow_codes = allowed;
    filter.allow_count = 2;
    return api.set_binding_filter(mod_id, "General", "Shortcut", &filter) != 0;
}
```

The host copies the allowed array during the call. Define Shortcut as CRIMSON_CONTROL_KEYBIND and persist its resulting STRING value. The mod's gameplay input handler performs the shortcut's action.

## Example 8. Update a status item

Expose an item keyed Connection in the Status tab, then replace it with the complete descriptor below when the state changes. Keep the same current state available to get_tab_content so a refresh preserves the display.

```cpp
bool UpdateConnection(const CrimsonModMenuApiV1& api,
                      const char* mod_id, bool connected) {
    CrimsonModSettingItem item{};
    item.key = "Connection";
    item.title = "Connection";
    item.control_type = CRIMSON_CONTROL_STATUS_BADGE;
    item.read_only = 1;
    item.default_value.type = CRIMSON_VALUE_STRING;
    item.default_value.str_val = "Waiting";
    item.current_value.type = CRIMSON_VALUE_STRING;
    item.current_value.str_val = connected ? "Ready" : "Waiting";
    item.constraints.status_tone = connected ? CRIMSON_STATUS_OK : CRIMSON_STATUS_WARNING;
    return api.update_item(mod_id, "Status", "Connection", &item) != 0;
}
```

An unloaded target can yield 0. Retain the status in owned state and use refresh for a later query when the view becomes relevant.

## Example 9. A custom row with input

The row displays an activation count and increments it on a normalized activation action. The row state is confined to render and input callbacks in this example.

```cpp
struct CounterRow {
    CrimsonModMenuApiV1 api{};
    int count = 0;
};

void DrawCounterRow(const char*, const char* item,
                    const CrimsonCustomRenderContext* ctx, void* user) {
    if (!ctx || !item || std::strcmp(item, "Counter") != 0) return;
    auto& state = *static_cast<CounterRow*>(user);
    char label[64]{};
    sprintf_s(label, "Activations: %d", state.count);
    state.api.draw_text_utf8(ctx->d2d1_render_target, label,
        ctx->left, ctx->top, ctx->right - ctx->left,
        ctx->bottom - ctx->top, nullptr);
}

int CounterInput(const char*, const char* item,
                 const CrimsonCustomInputEvent* event, void* user) {
    if (!event || !item || std::strcmp(item, "Counter") != 0) return 0;
    if (event->kind != CRIMSON_INPUT_ACTION ||
        event->action != CRIMSON_NAV_ACTIVATE) return 0;
    auto& state = *static_cast<CounterRow*>(user);
    if (state.count < 1000000) ++state.count;
    return 1;
}

CrimsonModSettingItem MakeCounterRow() {
    CrimsonModSettingItem item{};
    item.key = "Counter";
    item.title = "Counter";
    item.control_type = CRIMSON_CONTROL_CUSTOM_ROW;
    item.read_only = 0;
    item.constraints.custom_height = 80;
    return item;
}
```

For a dedicated registration, set user_data to the CounterRow instance, on_custom_row_render to DrawCounterRow, and on_custom_row_input to CounterInput. Return MakeCounterRow in the tab content. A mod with several features can place CounterRow inside its main state and route the callbacks to that member.

## Example 10. Localized metadata

Populate the translation map before registration, then keep it immutable while registered. The callback returns English as its fallback. Apply the same lookup pattern to tabs, item titles, descriptions, and options while retaining stable keys.

```cpp
#include <unordered_map>

struct ModTranslations {
    struct Labels { std::string name; std::string description; };
    std::unordered_map<std::string, Labels> languages;
};

int LocalizedInfo(const char* language, CrimsonModInfo* out, void* user) {
    if (!out) return 0;
    const auto& translations = *static_cast<const ModTranslations*>(user);
    const auto found = translations.languages.find(language ? language : "eng");
    if (found == translations.languages.end()) {
        *out = {"Example Mod", "Settings and display."};
    } else {
        out->mod_name = found->second.name.c_str();
        out->mod_description = found->second.description.c_str();
    }
    return 1;
}
```

Register LocalizedInfo as get_mod_info and pass the ModTranslations instance through user_data, or route it through a member of your main mod state. Each successful query returns a complete pair of name and description pointers with stable lifetime.
