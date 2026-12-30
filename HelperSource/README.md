# Ethanol helper source

This directory contains the Mac helpers, Windows launcher, Story menu plug-in and emote generator for Ethanol. Rebuilding these helpers does not require game files or a profile. No code from the Windows build is executed by this script.

## Build on Apple silicon

Install the Apple Command Line Tools, MinGW-w64 and Python 3 with NumPy. The tested toolchain was Apple Clang 21, MinGW-w64 GCC 16.2.0, Python 3.12.14 and NumPy 2.5.5. In this directory, choose a fresh output directory and supply the matching ViceHook DLL from the release.

```bash
brew install mingw-w64
python3 -m venv .venv
.venv/bin/python -m pip install numpy==2.5.5
PYTHON="$PWD/.venv/bin/python" bash rebuild.sh /path/to/ViceHook.dll "$PWD/outputs"
```

The script verifies the input DLL against SHA-256 `46392d8109bb86ebf2135725b2ad0a5aefc13c855d362841b74a8f68cbeb6db0`. Use the original DLL from [ViceHook 0.29.2](https://github.com/0x000NULL/vicehook/releases/tag/v0.29.2). The build uses its export table for linking and copies that DLL into the menu directory.

The outputs follow the layout of the app’s `Contents/Resources/Engine` directory. Stage them when building a new app, before signing it. Editing a signed app directly invalidates the signature.

| Sources | Output | Role |
| --- | --- | --- |
| `native/ethanol_boost.c` | `ethanol/native/ethanol_boost.dylib` | Wine and Rosetta thread scheduling |
| `native/ethanol_sound.c` | `ethanol/native/ethanol_sound.dylib` | Mac audio device changes |
| `native/ethanol_window.m` | `ethanol/native/ethanol_window.dylib` | Game window, frame counter, Dock and Story resume controls |
| `launcher/vodka_eb_launch.c` | `build/vodka_eb_launch.exe` | Starts the bundled renderer with Ethanol’s graphics helper |
| `menu/` | `ethanol/menu/mods/EthanolMenu.asi` | Story commands from the Mac launcher |
| `emotes/` | `ethanol/menu/mods/emotes.bin` | Eight procedural emotes, sampled at 15 Hz |

The app’s D3D12 helper has its own build in `ResumeShim`. Build the renderer and other dependencies separately. The Mac helpers use ad hoc signatures. Toolchain changes can affect binary hashes.

## Provenance and notices

The Ethanol helper code is distributed under [GPL version 3](LICENSE). The release menu omits development controls. Its SDK headers and portions of the menu are based on [ViceHook](https://github.com/0x000NULL/vicehook/tree/v0.29.2) by Ethan Aldrich, under the [MIT license](licenses/VICEHOOK_LICENSE). Keep the [third-party notice](licenses/VICEHOOK_NOTICE.md) with the DLL. It covers bundled components including MinHook.

The ViceHook header `menu/sdk/natives.h` converts entries from ScriptHook VI’s GTA VI NativeDB (modpapi/scripthook-vi, commit `505c54a`, dataset `1794606036`) into C++ wrappers. See [CC BY 4.0](licenses/LICENSE-nativedb) and the attribution in the header. The emote generator uses Ethanol’s movement functions and numeric rig calibration. The export excludes captured frames, music, and game archives.
