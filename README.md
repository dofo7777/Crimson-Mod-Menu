# Crimson Mod Menu
<img src="src/resources/icons/cmm_mod_menu.svg" width="128px">

Crimson Mod Menu brings mod settings, host managed persistence, managed logging, multi mod safe hooking, memory scanning, radial shortcuts, custom pages, and game overlays into Crimson Desert through a versioned C API and header only C++ SDK.

Version 2.2.5 draws the menu and registered overlays directly into the game's UI layer on Direct3D 12. See [Rendering and display](wiki/Rendering.md) and [Troubleshooting](wiki/Troubleshooting.md).

On Windows, DualShock 4, DualSense and DualSense Edge work over USB or Bluetooth without Steam Input. On DualShock 4, press L1 + Share to open the menu or R1 + Share to open the radial menu. On DualSense and DualSense Edge, use Create in place of Share.

To use the touchpad instead, start [controller binding capture](wiki/Bindings.md#playstation-buttons), press the pad down together with L1, then release both. This requires a native controller report that exposes the click.

## SDK files to download and how to install

Players and mod authors install different files:

1. Runtime plugin for players: Download CrimsonModMenu.asi from [Nexus Mods](https://www.nexusmods.com/crimsondesert/mods/4701) and place it in Crimson Desert\bin64\CrimsonModMenu.asi alongside your ASI loader.
2. Header only C++ SDK for C++ mod authors (recommended): Clone the [Crimson Mod Menu GitHub repository](https://github.com/dofo7777/Crimson-Mod-Menu) or download the five core header files directly from the [include folder on GitHub](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/include) (crimson_mod_menu.hpp, crimson_mod_menu_api.h, crimson_mod_menu_api_query.h, crimson_mod_menu_enable_api.h, crimson_mod_menu_version.h) into your mod project's include folder, add that folder to your compiler include path, and include crimson_mod_menu.hpp. No .lib or static import library is needed; the SDK resolves CrimsonModMenu.asi at runtime.

The main C++ SDK header includes drawing batches, text measurement and reusable images. Mods using legacy drawing slots should update to the unified drawing API. See [drawing layers](wiki/Overlays.md) and [drawing compatibility](wiki/Overlays.md#compatibility).

3. Pure C ABI headers for C mods: Download crimson_mod_menu_api.h, crimson_mod_menu_api_query.h, crimson_mod_menu_enable_api.h, and crimson_mod_menu_version.h from the [include folder on GitHub](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/include) and include crimson_mod_menu_api.h.
4. BSX Lua SDK: Download crimson_menu.lua from the [sdk bsx_lua folder on GitHub](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/sdk/bsx_lua), place it in scripts\<your_mod>\lib\crimson_menu.lua, and load it with require("lib.crimson_menu").

| File | GitHub source location | Who needs it |
| --- | --- | --- |
| CrimsonModMenu.asi | [Nexus Mods](https://www.nexusmods.com/crimsondesert/mods/4701) | Players (in bin64) |
| crimson_mod_menu.hpp | [include/crimson_mod_menu.hpp](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/include/crimson_mod_menu.hpp) | C++ mod authors |
| crimson_mod_menu_api.h | [include/crimson_mod_menu_api.h](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/include/crimson_mod_menu_api.h) | All C & C++ mod authors |
| crimson_mod_menu_api_query.h | [include/crimson_mod_menu_api_query.h](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/include/crimson_mod_menu_api_query.h) | All C & C++ mod authors |
| crimson_mod_menu_enable_api.h | [include/crimson_mod_menu_enable_api.h](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/include/crimson_mod_menu_enable_api.h) | All C & C++ mod authors |
| crimson_mod_menu_version.h | [include/crimson_mod_menu_version.h](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/include/crimson_mod_menu_version.h) | Optional version checks |
| crimson_menu.lua | [sdk/bsx_lua/crimson_menu.lua](https://github.com/dofo7777/Crimson-Mod-Menu/blob/master/sdk/bsx_lua/crimson_menu.lua) | BSX Lua mod authors |

Working reference mods in the source repository:

1. [tests/sample_mod](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/tests/sample_mod) (full control gallery)
2. [examples/bsx_lua/damage_multiplier](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/examples/bsx_lua/damage_multiplier) (BSX Lua)

## AI Integration Skill

Mod authors using AI coding assistants can use the integration prompt from [sdk/skills/crimson-mod-menu-integration](https://github.com/dofo7777/Crimson-Mod-Menu/tree/master/sdk/skills/crimson-mod-menu-integration). It includes SDK driven ABI validation templates, an option mapping worksheet, an INIMETA & INI Master & JSON migration guide, and a local Windows x64 probe.

1. Start a conversation in your AI coding assistant.
2. Add the target mod project to that conversation.
3. Send the following instruction, replacing the Windows path with your local Crimson Mod Menu checkout when needed:

```text
Follow the Crimson Mod Menu integration instructions in:
A:\path\to\Crimson-Mod-Menu\sdk\skills\crimson-mod-menu-integration\SKILL.md
and:
A:\path\to\Crimson-Mod-Menu\sdk\skills\crimson-mod-menu-integration\references\MIGRATION_GUIDE.md
Integrate this mod with Crimson Mod Menu, validate it locally for Windows x64, and report any remaining runtime tests.
```

4. Ask the assistant to follow the prompt for every integration task in that conversation.

## Quickstart

1. Include the header: Add include/ to your include path and include crimson_mod_menu.hpp (or crimson_mod_menu_api.h for pure C).
2. Declare your settings with crimson::App and crimson::Setting<T>: Bind UI controls directly to thread safe crimson::Setting variables, add localization, tooltips, hotkeys, and managed logging & host persistence with fluent builder methods.
3. Bootstrap safely outside DllMain with crimson::ModRunner: Start your worker thread in DLL_PROCESS_ATTACH, call RequireAndStart(), and install multi mod safe hooks with ScanAndHook().
4. Shut down cleanly: Call g_runner.Detach(reserved) and g_app.Stop() on unload. Stop() drains active callbacks, unregisters the mod, removes managed hooks & hotkeys, and flushes managed logs automatically.

## Your first mod

The recommended starter uses crimson::App, crimson::Setting<T>, and crimson::ModRunner so connection, host persistence, thread safety, callback exception isolation, teardown synchronization, and multi mod safe hooks are handled for you automatically:

```cpp
#include "crimson_mod_menu.hpp"
#include <cstring>

namespace {

crimson::Setting<bool> g_feature_enabled{true};
crimson::Setting<float> g_damage_scale{1.5f};
crimson::App g_app("example_mod", "Example Mod", "1.0.0", "Your Name");
crimson::ModRunner g_runner;

using TargetFn = void(*)(void*, float);
TargetFn g_orig_target = nullptr;

void DetourTarget(void* self, float dt) {
    if (g_feature_enabled.Get() && g_app.IsEnabled()) {
        // Apply mod behavior here safely from any game thread.
    }
    if (g_orig_target) g_orig_target(self, dt);
}

void RunExampleMod(const std::atomic<bool>& stop_requested) {
    g_app.Description("Example mod using the declarative C++ SDK.")
         .EnableLogging(5, CRIMSON_LOG_INFO)
         .EnablePersistence();

    auto sec = g_app.Tab("General", "General").Section("Main", "Main");
    sec.Toggle("FeatureEnabled", "Enable feature", g_feature_enabled)
       .Description("Turn the example gameplay hook on or off.")
       .Radial()
       .OnBoolChange([](bool enabled) {
           g_app.LogInfo(enabled ? "Feature enabled" : "Feature disabled", "settings");
       });

    sec.Slider("DamageScale", "Damage scale", g_damage_scale, 0.25f, 5.0f, 0.25f, "%.2fx");

    // Waits for CrimsonModMenu.asi (cancellable on unload), prompts if missing,
    // restores saved INI settings, and registers the mod automatically.
    if (!g_app.RequireAndStart(crimson::v1::kHostWaitDefault, &stop_requested)) return;

    // One-line signature scan + multi-mod safe hook (auto-pauses when mod is disabled).
    g_app.ScanAndHook("48 89 5C 24 ?? 57 48 83 EC 20", &DetourTarget, &g_orig_target, "example_target");
    g_app.LogInfo("Example mod ready", "lifecycle");
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_runner.Attach(module, &RunExampleMod);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_runner.Detach(reserved);
        if (reserved == nullptr) g_app.Stop();
    }
    return TRUE;
}
```

Existing binaries keep their API table offsets and registration ABI. Seven retired drawing and font calls return zero and report an error. Rebuild affected features using the [drawing migration table](wiki/Overlays.md#compatibility). The updated SDK warns when a deprecated call is compiled.

[Diagnostics](wiki/Usage.md#read-performance-diagnostics) shows four independent memory plots and four utilisation plots. Each memory plot adjusts its limits to recent samples. The compact performance overlay includes a white FPS line. Mods can opt in to [independent charts](wiki/Charts.md) while existing charts retain their shared axes.

## Documentation

Full documentation is available at https://dofo7777.github.io/Crimson-Mod-Menu

1. Player guide: [Installation](https://dofo7777.github.io/Crimson-Mod-Menu/#/Installation), [Usage](https://dofo7777.github.io/Crimson-Mod-Menu/#/Usage), [Configuration](https://dofo7777.github.io/Crimson-Mod-Menu/#/Configuration), [Callback Timeouts](https://dofo7777.github.io/Crimson-Mod-Menu/#/Callback-Timeouts), [Troubleshooting](https://dofo7777.github.io/Crimson-Mod-Menu/#/Troubleshooting)
2. Quickstart and recommended host services: [API Quickstart](https://dofo7777.github.io/Crimson-Mod-Menu/#/Quickstart), [Host Persistence](https://dofo7777.github.io/Crimson-Mod-Menu/#/Host-Persistence), [Managed Logging](https://dofo7777.github.io/Crimson-Mod-Menu/#/Logging), [Hooks and Memory Scanning](https://dofo7777.github.io/Crimson-Mod-Menu/#/Hooks-and-Scanning), [Enabling Mods](https://dofo7777.github.io/Crimson-Mod-Menu/#/Enabling-Mods)
3. Settings and UI controls: [Registration](https://dofo7777.github.io/Crimson-Mod-Menu/#/Registration), [Settings](https://dofo7777.github.io/Crimson-Mod-Menu/#/Settings), [Controls](https://dofo7777.github.io/Crimson-Mod-Menu/#/Controls), [Actions and Layout](https://dofo7777.github.io/Crimson-Mod-Menu/#/Actions-and-Layout), [Bindings](https://dofo7777.github.io/Crimson-Mod-Menu/#/Bindings), [Hotkey Listeners](https://dofo7777.github.io/Crimson-Mod-Menu/#/Hotkeys), [Radial Quick Menu](https://dofo7777.github.io/Crimson-Mod-Menu/#/Radial-Menu), [Tooltips](https://dofo7777.github.io/Crimson-Mod-Menu/#/Tooltips), [Toasts](https://dofo7777.github.io/Crimson-Mod-Menu/#/Toasts), [Dialogs](https://dofo7777.github.io/Crimson-Mod-Menu/#/Dialogs), [Charts](https://dofo7777.github.io/Crimson-Mod-Menu/#/Charts)
4. High customization: [Updates](https://dofo7777.github.io/Crimson-Mod-Menu/#/Updates), [Custom Pages and Rows](https://dofo7777.github.io/Crimson-Mod-Menu/#/Pages), [Overlays](https://dofo7777.github.io/Crimson-Mod-Menu/#/Overlays), [Text and Editors](https://dofo7777.github.io/Crimson-Mod-Menu/#/Text), [Fonts](https://dofo7777.github.io/Crimson-Mod-Menu/#/Fonts), [Audio](https://dofo7777.github.io/Crimson-Mod-Menu/#/Audio), [Localization](https://dofo7777.github.io/Crimson-Mod-Menu/#/Localization), [External INI Workflow](https://dofo7777.github.io/Crimson-Mod-Menu/#/External-INI), [BSX Lua Integration](https://dofo7777.github.io/Crimson-Mod-Menu/#/BSX-Lua)
5. SDK, compatibility, and reference: [C++ Client and Helpers](https://dofo7777.github.io/Crimson-Mod-Menu/#/Cpp), [Examples](https://dofo7777.github.io/Crimson-Mod-Menu/#/Examples), [Safety](https://dofo7777.github.io/Crimson-Mod-Menu/#/Safety), [Versions and Compatibility](https://dofo7777.github.io/Crimson-Mod-Menu/#/Versions), [API Reference](https://dofo7777.github.io/Crimson-Mod-Menu/#/Reference)

## Licensing

The host, the public API headers, the C++ SDK, the sample mod and the Wiki including its usage examples are licensed under the [MIT License](LICENSE). Independent mods may use their own license, including a proprietary license.

Third party notices are provided in [Licenses.txt](Licenses.txt). Audio and other resources extracted from Crimson Desert belong to Pearl Abyss and are excluded from these software licenses. This attribution does not apply to the original custom icons created for this project.
