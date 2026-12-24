# Shadow Projector 0.1.0

By ByOCIRE

The flames inside interiors now cast shadows: candles, chandeliers, braziers and
fireplaces project the shadows of furniture, walls and objects, in the right direction.

## Requirements

| Item | Notes |
|---|---|
| Skyrim **1.7.104** | Tested |
| Skyrim **1.6.1170** and **1.5.97** | Same DLL, **not tested in game yet**. Use the SKSE64, Address Library and Community Shaders builds made for your game version |
| SKSE64 matching your game version | Required |
| Address Library for SKSE Plugins | Required |
| Community Shaders **2.0.8** | Required; this is the version tested |
| SKSE Menu Framework | Optional. Without it there is no menu, only the NUMPAD 8 key and the settings file |

## First of all: you need real light sources

A shadow comes from a **real fire light**. In the original game, most candles are
decoration only: they glow, but they have no light of their own, so they cast no shadow.

| Lighting mod | Result in testing |
|---|---|
| CS Light, True Light and Light Placer | Recommended |
| ReLight | Recommended |
| ELFX and Lux | Close to the original game: shadows appear wherever there is a well-placed fire light |
| None | Works, but many candles will not cast shadows |

## Installation (Mod Organizer 2)

1. Install and test the requirements and your lighting mod.
2. Drag the Shadow Projector `.zip` file into MO2 and enable the mod.
3. Start the game through SKSE and enter an interior with candles.

There is no plugin file (`.esp`), and nothing is written to your save.

**To update:** close the game, install over the old version and choose **Merge**. This
keeps your settings.

**When you change lighting mods:** clear the Community Shaders shader cache (in MO2 it is
usually in `overwrite/ShaderCache`). The Shadow Projector cache does not need to be
deleted.

## Settings

Open the SKSE Menu Framework menu and go to **Shadow Projector > Settings**.

| Setting | Default | What it does |
|---|---|---|
| Shadows enabled | On | Turns the shadows on and off. The **NUMPAD 8** key does the same, but only until you close the game |
| Style | Bold | **Bold:** clearly visible, also under beds and tables. **Natural:** follows the light of each flame, softer far from it |
| Strength | 100% | From 0 to 200%, separate for each style |
| Edge softness | 35% | Lower = sharper edge. Higher = softer edge |
| Performance protection | On | Lightens the shadows if they make the game drop below about 57 FPS |
| Maximum flames with shadows | 32 | The closest ones have priority |

**With ReLight:** if the shadows look too weak, raise the strength. If the walls around
windows get too dark, lower it a little.

The settings are saved in `SKSE/Plugins/ShadowProjector/ShadowProjector.json`. The file is
created the first time you change something. With MO2 it may appear in the `overwrite`
folder.

## What the mod does not do

- It does not work outdoors.
- Characters, plants, moving cloth and glass do not cast shadows.
- Light coming from windows does not cast shadows.
- Very white or bluish lights, such as some Dwemer lamps, are not recognized as fire.
- Some fires already have a shadow made by the game itself. Our settings do not change
  that shadow.

## Compatibility

| Mod | Status |
|---|---|
| Lamplighter | Not compatible. Shadow Projector turns itself off if it finds it |
| ENB | Not tested |
| Windows with PBR materials | Not tested; they may look darker in shadow |

## Troubleshooting

| What happens | What to check |
|---|---|
| No shadows at all | Are you in an interior? Are the shadows on (NUMPAD 8)? Do you have a mod that adds real lights? |
| Only some candles have no shadow | They probably have no light of their own |
| The game is slow | Lower the maximum number of flames and keep the performance protection on |
| The game crashed | Save the two files below **before starting the game again** |

In `Documents/My Games/Skyrim Special Edition/SKSE/`:

1. `ShadowProjector.log`: it is replaced every time the game starts.
2. `crash-(date and time).log`: it only exists if you use a crash logger.

## Uninstalling

Close the game and disable the mod. Your save is not affected.

## License

GPL-3.0-or-later. The source code is linked on the mod page.
