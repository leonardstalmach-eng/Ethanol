# Ethanol replay plug-ins

These two Windows x64 plug-ins run in Ethanol’s isolated offline replay session. `Camera.cpp` reports camera changes and F9 requests. A scripted camera can also be a gameplay transition, so the camera signal alone cannot identify a particular cutscene.

**Ethanol Replay is a modified version of [Dear Diary by githmagl](https://github.com/githmagl/dear-diary).** The standalone plug-in is based on [v3.8.3](https://github.com/githmagl/dear-diary/tree/6aecf1d8688c0b89898e8819dfec073ebba18e74). On 2026-12-31 Ethanol added [the request bridge](diary/src/ethanol_bridge.inc) and changed [dear_diary.cpp](diary/src/dear_diary.cpp) to identify this build in its menu and settings, process requests on the storage worker and wait for gameplay before starting the next replay. A switch reloads the session’s base save inside the same process. The unmodified [mission catalog](../../Replay/missions_catalog.json) is runtime data.

## Rebuild on macOS

Use Homebrew’s `mingw-w64` for GCC and GNU binutils. Extract the [LLVM-MinGW UCRT universal archive](https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-macos-universal.tar.xz) separately. The tested versions were GCC 16.2.0, GNU binutils 2.47.20260726 and LLVM-MinGW 20261215 (Clang 23.1.8). The archive’s SHA-256 is `b4351e7d29b9b0a706802a29e9006b0c617e06608d8d781d521d463c783bf46c`.

From this directory, supply [ViceHook 0.29.2](https://github.com/0x000NULL/vicehook/releases/tag/v0.29.2) and a new output directory. The script checks the DLL’s SHA-256, reads its exports and compiles against the sibling [SDK](../menu/sdk). It needs no game, player profile or network access and runs no Windows code.

```bash
brew install mingw-w64
LLVM_MINGW=/path/to/llvm-mingw-20261215-ucrt-macos-universal \
  bash rebuild.sh /path/to/ViceHook.dll "$PWD/outputs"
cmp outputs/EthanolCamera.asi ../../Replay/EthanolCamera.asi
cmp outputs/EthanolReplay.asi ../../Replay/EthanolReplay.asi
```

The script prints both SHA-256 hashes. The comparison commands are silent when the binaries match. Toolchain changes can affect the output. To use your own build, stage both files in `Replay/` at the repository root. If you have reviewed local changes that produce different hashes, update the corresponding digest pins in [opening.py](../../opening.py) before packaging and signing. Keep the two helpers out of Story and Online mod folders.

## Credits and licensing

The Ethanol code and modified Dear Diary plug-in are distributed under [GPL version 3](diary/LICENSE) without warranty. Dear Diary © 2026 githmagl. Keep [the upstream notice and additional terms](diary/NOTICE.md), source credits, in-app attribution and modification labels. The notice also covers the Kerosene interface. See the [ViceHook MIT license](../licenses/VICEHOOK_LICENSE), [third-party notices](../licenses/VICEHOOK_NOTICE.md) and [GTA VI NativeDB attribution](../README.md#provenance-and-notices) and [CC BY 4.0 license](../licenses/LICENSE-nativedb) for SDK dependencies.
