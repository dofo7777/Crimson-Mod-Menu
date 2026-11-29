# Installation

## Requirements

Use the Windows x64 edition of Crimson Desert and an ASI loader configured for the game. CrimsonModMenu.asi is the menu plugin. Each participating mod also needs its own installed plugin and Crimson Mod Menu integration.

The menu supports Direct3D 12 and Direct3D 11 presentation. Overlay render callbacks expose SDR, scRGB, and HDR10 display information so a mod can adapt its drawing.

## Install

1. Close Crimson Desert.
2. Open the game's installation directory and locate bin64.
3. Place CrimsonModMenu.asi in bin64, following the ASI loader's loading instructions.
4. Install the compatible mods you want to use according to their installation instructions.
5. Launch the game and press F5 after the game window is ready.

For a default Steam installation, the menu plugin location is C:\Program Files (x86)\Steam\steamapps\common\Crimson Desert\bin64\CrimsonModMenu.asi.

The menu creates CrimsonModMenu.ini beside its plugin when an existing configuration is absent. See [Configuration](Configuration.md) for the available options.

## First launch

Open the menu with F5, or use LB + View on an Xbox style controller. The list contains the menu's own settings and mods that have registered with it. Select a mod to open its homepage or settings tabs.

Try changing a simple setting, then use the Save prompt. Restart the game and check that the setting returns as expected. Persistence is provided by the participating mod.

## Update

Close the game, retain a copy of CrimsonModMenu.ini, the CrimsonModMenu.mods folder, and any mod configuration you want to preserve, then replace CrimsonModMenu.asi with the intended version. Keep each participating mod aligned with the API compatibility information supplied for that version.

After updating, open the menu and check the installed mods, their tabs, and any custom overlays. Product and API versions are described in [Versions](Versions.md).

## Remove

Close the game and remove CrimsonModMenu.asi from the loader's plugin location. Retaining CrimsonModMenu.ini preserves the menu configuration for a later installation. Review each dependent mod's requirements before changing its installation.
