# Integration Prompt & Probe Usage

## Using the Integration Prompt

Download the sdk/skills/crimson-mod-menu-integration folder from the Crimson Mod Menu repository. Start a conversation in an AI coding assistant that can read the local Windows files you provide, add the target mod project and the downloaded integration folder to that conversation, then send this instruction:

```text
Follow the Crimson Mod Menu integration instructions in:
A:\path\to\Crimson-Mod-Menu\sdk\skills\crimson-mod-menu-integration\SKILL.md
and:
A:\path\to\Crimson-Mod-Menu\sdk\skills\crimson-mod-menu-integration\references\MIGRATION_GUIDE.md
Integrate this mod with Crimson Mod Menu, validate it locally for Windows x64, and report any remaining runtime tests.
```

Replace the Windows path with the location of your Crimson Mod Menu checkout. Ask the assistant to follow the prompt for every integration task in that conversation.

## Running the Local ABI Probe

From the crimson-mod-menu-integration skill folder in PowerShell, point -SdkRoot to a local Crimson Mod Menu repository checkout or SDK directory containing include/:

```powershell
.\scripts\Validate-Integration.ps1 -SdkRoot 'C:\path\to\Crimson-Mod-Menu'
```

Requirements: Windows, PowerShell 5.1 or later, CMake 3.25+, and a Visual Studio x64 C++ toolchain. Pass -Generator to select a specific Visual Studio generator, or -CheckOnly to verify the public entry headers and the required enable API header without building.

The probe compiles the integration templates and loads a synthetic CrimsonModMenu.asi fixture to exercise API negotiation, older prefixes, malformed tables, registration, and settings callbacks. The full fixture uses the API v1 table size from the target SDK and supplies stubs for input capture and ownership functions when the headers declare them. When tests/unit_tests/test_api_v1_layout.h is present in -SdkRoot, it also validates upstream x64 struct layout assertions. Always test the built Release x64 .asi against a real Crimson Mod Menu host in game to verify full capabilities, INI I O, and gameplay behavior.

## Verifying drawing and native host imports

The offline probe checks that the unified C++ header can carry a draw list through a registered layer. It exercises shorter version 1 tables, missing drawing and measurement functions, synchronous command submission and layer removal. It does not render a game frame.

To check a local host binary for Direct2D, DirectWrite and DIB imports, pass NativeHostBinary from a Visual Studio developer shell.

```powershell
.\scripts\Validate-Integration.ps1 -SdkRoot 'C:\path\to\Crimson-Mod-Menu' -NativeHostBinary 'C:\path\to\CrimsonModMenu.asi'
```

The import check only covers visible imports. In game, verify overlays, resize, HDR and performance on the target renderer. Crimson Mod Menu 2.2.1 uses D3D12 UI Hook.
