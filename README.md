# Lumbra - Interior Flame Shadows

SKSE plugin for Skyrim Special Edition and Anniversary Edition that makes the flames
inside interiors (candles, chandeliers, braziers, fireplaces) cast real-time shadows.
It works on top of Community Shaders.

For installation, settings and known limitations, see [docs/GUIDE.md](docs/GUIDE.md).

## Requirements

- Skyrim 1.7.104 (tested), 1.6.1170 or 1.5.97 (same DLL, not tested in game yet) and
  the matching SKSE64
- Address Library for SKSE Plugins
- Community Shaders 2.0.8 (the version tested)
- SKSE Menu Framework (optional)

## How it works

- `engine/` reads the active lights and nearby models on the main thread and
  decides which lights are flames. The model scan is split over several frames.
- `render/ShadowMaps` draws one small cube shadow map per flame, and redraws it only
  when something changes. Flames off screen are updated last and less often.
- `render/OverlayPass` runs after Community Shaders finishes its deferred lighting.
  For each pixel it estimates how much light came from the blocked flames and removes
  that share.
- `render/GlowPass` keeps lit window glass from being darkened.
- `render/LoadGuard` lightens the shadows when the game is slow because of them.

## Building

You need Visual Studio with the C++ tools, CMake 3.21 or newer, and vcpkg.

1. Get CommonLibSSE-NG (tested with version 13.1.0) into `lib/commonlibsse-ng`:

   ```powershell
   git clone --recurse-submodules --branch v13.1.0 https://github.com/alandtse/CommonLibSSE-NG.git lib/commonlibsse-ng
   ```

2. Configure. Change the vcpkg path if yours is different:

   ```powershell
   cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
   ```

3. Build:

   ```powershell
   cmake --build build --config Release
   ```

The plugin is written to `build/Release/Lumbra.dll`. Copy it to
`Data/SKSE/Plugins/`.

Log messages, test names and most files in `docs/` are in Portuguese.

## License

Copyright (C) 2026 ByOCIRE

This program is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software Foundation,
either version 3 of the License, or (at your option) any later version. It is
distributed without any warranty. See [LICENSE](LICENSE), with the additional
permissions in [EXCEPTIONS.md](EXCEPTIONS.md).

In those exceptions, the Modded Code is Skyrim and its variants, and the Modding
Libraries are SKSE, CommonLib (and its variants) and Windows.

The light falloff curve, the G-buffer normal decoding, the light flags and the room
rule follow [Community Shaders](https://github.com/community-shaders/skyrim-community-shaders)
(GPL-3.0). Other components are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This project is not affiliated with Bethesda and contains no game files.
