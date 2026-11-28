# Versions and Compatibility

## Documentation baseline

| Version dimension | Value | Meaning |
| --- | --- | --- |
| Product version | 1.0.0 | Crimson Mod Menu product identity covered by this edition |
| API version | 1 | Function table selected through CrimsonModMenu_GetApi |
| Registration ABI version | 1 | Value supplied in CrimsonModRegistration.abi_version |
| Function table | CrimsonModMenuApiV1 | Complete set of 24 v1 operations |

These are separate version dimensions. A participating mod also has its own mod_version string. API compatibility is determined by negotiation and matching data layouts.

## CrimsonModMenu_GetApi

The entry point accepts uint32_t api_version, void* out_api, and uint32_t out_size, and returns int. Resolve it using CrimsonModMenuGetApiFn.

A successful request returns 1 and copies the complete requested table, including api_version and struct_size. Storage must hold the complete table. Any additional tail space remains unchanged.

An unsupported version, null output pointer, or insufficient capacity returns 0 and leaves the output unchanged. Initialize the destination before querying and use it after a successful result.

The supported request in this edition is CRIMSON_MOD_MENU_API_VERSION_1. The registration uses CRIMSON_MOD_SETTINGS_ABI_VERSION. Both constants equal 1.

## ABI requirements

Use Windows x64 data layout and the standard ABI alignment. Fill registration.struct_size with sizeof(CrimsonModRegistration); the host requires the exact registration size for this contract. Set reserved fields to zero.

Each API table belongs to its requested version. Verify the returned version and size before using its members. Future API versions can define their own types and negotiation values while maintaining explicit compatibility choices.

## Loading and reloading

The copied function pointers remain valid while the host is loaded. The table itself is a copy held by the caller, and the caller coordinates its lifetime with the host. Stop host calls before host unload and acquire a fresh table after reload.

The C++ connection helper validates all 24 v1 function pointers. Delayed initialization can retry the same negotiation once the host becomes available.

## Optional exports

CrimsonModMenu_GetAudioApi negotiates CrimsonAudioApiV1, audio API version 1. Main API version 1 and registration ABI version 1 retain their layouts. Check extension support and handle playback acceptance separately from device readiness. [Audio](Audio.md) documents the catalogue, parameters, and lifecycle.

CrimsonModMenu_GetHotkeyApi negotiates the optional CrimsonHotkeyApiV1 extension, version 1. Main API version 1 and registration ABI version 1 retain their layouts. Check extension availability before registering [hotkey listeners](Hotkeys.md).

CrimsonModMenu_CopyGameFont and CrimsonModMenu_GameFontRevision are resolved separately. Their availability can be checked independently of API version 1. [Fonts](Fonts.md) explains the extension's result and ownership rules.

CrimsonModMenu_OverlayState is an optional layer state query resolved separately from the table. [Overlays](Overlays.md) describes its three result values.

CrimsonModMenu_Shutdown is a host lifecycle operation. A participating mod uses unregister_mod to end its own integration.

## Feature coverage

This edition covers mod metadata, localized tabs, 24 control types, binding filters, runtime content updates, custom pages and rows, overlay layers, text drawing, interactive editors, and queued dialogs. Use capability checks for optional exports and the documented version contract for table operations.

When preparing a mod update, verify connection, registration, settings round trips, save behavior, callback cleanup, and any optional extensions the mod uses. Keep the mod's declared compatibility aligned with the version actually validated.
