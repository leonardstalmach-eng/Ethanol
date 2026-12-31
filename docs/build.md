# Building Ethanol Integrated 2.4.4

The [Quick Resume implementation notes](../EngineFix/README.md) describe the launcher and renderer changes. The engine archive already includes both GPU modules.

For normal use, download [Ethanol-Mac.zip](https://github.com/leonardstalmach-eng/Ethanol/releases/download/v2.4.4/Ethanol-Mac.zip) and follow [Setup](setup.md). The following steps are for developers.

## Build the launcher

Use Apple silicon, macOS 14 or newer and Xcode Command Line Tools with a recent Swift compiler. For Python packaging use Python 3.14 or Python 3.9+ with `zstd` installed. A game, Wine profile and Apple toolkit are unnecessary for the offline checks.

```bash
git clone --branch v2.4.4 --depth 1 https://github.com/leonardstalmach-eng/Ethanol.git
cd Ethanol
./build.sh
./check.sh "build/Ethanol Integrated.app"
```

The build uses a fresh directory, compiles the Swift client, includes the local scripts, and assembles an ad hoc signed app. The script refuses to replace an existing app. Pass a new directory as the first argument for another build.

The default launcher build reads the precompiled engine components from the matching GitHub release. The [importer](../prepare_components.py) accepts only the files in [the inventory](../engine-inventory.txt) and checks each imported file against its [SHA-256 digest](../component-sha256.txt). It never executes the downloaded launcher. Set `ETHANOL_MAC_ZIP` to an existing 2.4.4 ZIP to use it offline. The separate [Python packaging step](python-runtime.md) supports `ETHANOL_PYTHON_ARCHIVE` for offline builds.

## Replay plug-ins

[prepare_replay.py](../prepare_replay.py) reads two SHA-256 pinned plug-ins from the same 2.4.4 release ZIP, or uses exact local builds in `Replay/`. For a fully offline build set both `ETHANOL_MAC_ZIP` and `ETHANOL_REPLAY_ZIP` to the complete 2.4.4 archive and supply the Python archive above. If building modified plug-ins, follow the [rebuild guide](../HelperSource/replay/README.md) and review and update both the build pins and the runtime pins in `opening.py`. The catalog and plug-in sources are included in this tag. The engine is unchanged from 2.4.3.

## Source for the bundled renderer and helpers

- Download [Ethanol-Engine-Source-2.4.3.tar.gz](https://github.com/leonardstalmach-eng/Ethanol/releases/download/v2.4.3/Ethanol-Engine-Source-2.4.3.tar.gz). Check it against the release checksum file. This contains the modified GPL engine workspace, the original project notices, patches, replacement shader sources and the cross-build script. Unpack it and follow its README to build `vodka.exe`. The base revision is [VODKA 0.9.0, e71f45a](https://git.gtahub.st/github/skuza-oss--vodka/releases/tag/v0.9.0). Use a neutral build directory without personal information. Cargo embeds some source paths.
- [Mac helpers, Windows launcher, Story menu and emotes](../HelperSource/README.md) include source, rebuild commands, dependency notices and the expected ViceHook version. The bundled copy of ViceHook is distributed with its MIT notice.
- Run `bash ResumeShim/rebuild.sh` with MinGW-w64 to rebuild the graphics helper. Its output is `ResumeShim/build/d3d12_eb_shim.dll`.
- The AMD FSR libraries are redistributed as binaries under [AMD’s terms](../Embedded/ethanol/runtime/fsr/LICENSE.md). The shader folder includes 96 compiled replacements and their interface files. The shadow fix runs in the shader translator. The Apple MetalFX bridge is provisioned at launch from the player’s installed GPTK 3 runtime.

## Assemble a modified build

Start with the contents of `Ethanol Integrated.app/Contents/Resources/Engine` from the verified ZIP in a new directory. Replace the relevant build products there, preserving their relative paths. For a build from local inputs, set `ETHANOL_COMPONENTS` to that directory. The inventory and hashes are still enforced.

If you intentionally built a different component, review the new file and update that component’s hash in your own checkout before building. Compiler versions, paths and signing can change the hashes. Never substitute someone else’s unverified components or add game files, local profiles, session data or proprietary runtime files to the package.

The [release test script](../check.sh) verifies the signature and inventory and runs the Python, native and synthetic viewer tests. Game launch and server compatibility require separate testing.
