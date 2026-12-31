# Ethanol for Mac

## Ethanol Integrated 2.4.4 · Live mission switching

[**Download the integrated Mac app**](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.4.4) · [Setup and controls](https://github.com/leonardstalmach-eng/Ethanol/blob/v2.4.4/docs/setup.md) · [Source and credits](https://github.com/leonardstalmach-eng/Ethanol/tree/v2.4.4)

The Apple silicon app includes a modified VODKA 0.9.0 engine, offline file viewer and community server browsers. No separate Vodka installation is needed. For play, bring your own game files, Scarlett executable and Apple Game Porting Toolkit 3.0 image. Setup prepares Wine. The app targets macOS 14+ and requires Rosetta for play.

**Switch missions without closing the game.** Start with **Missions** (⌘7) and a free-roam Story save. Search for `tested scene` for two examples. Use **Switch** during an active replay, or tick **Choose next after scene**. Switching reloads the replay save and replaces the current replay. Scene cues are experimental. [Replay instructions and limitations](https://github.com/leonardstalmach-eng/Ethanol/blob/v2.4.4/docs/setup.md#switch-missions-and-cutscenes)

**“Ethanol Integrated” Not Opened?** This preview is ad hoc signed and unnotarized. [Verify your download and see Apple’s first-open instructions](https://github.com/leonardstalmach-eng/Ethanol/blob/v2.4.4/docs/setup.md#if-macos-says-ethanol-integrated-not-opened).

**Quick Resume** is still available in regular Story. Before updating, resume any held session, save in game and quit the old app. [M5 measurements](https://github.com/leonardstalmach-eng/Ethanol/blob/v2.4.4/docs/performance.md#story-quick-resume) · [Privacy and limitations](https://github.com/leonardstalmach-eng/Ethanol/blob/v2.4.4/docs/review.md)

## Alternative WinMac 2.5.1 preview

The instructions below cover the separate WinMac preview on this branch. Its version number follows a different release series.

Drop your GTA VI folder and Scarlett into Setup. Story and experimental VI:MP Online now share one verified WinMac download on compatible Apple silicon Macs. The file viewer works offline.

**[Download 2.5.1 for Mac](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.5.1)** · [Setup guide](docs/setup.md) · [M5 performance](docs/performance.md) · [Technical guide](docs/architecture.md) · [Privacy and limitations](docs/review.md)

<img src="docs/images/launcher.png" width="840" alt="Ethanol in dark mode with the Normal preset, 720p output, MetalFX at 67 percent and frame generation off">

*Launcher preview with sample session data. The measured results are below.*

## First launch with WinMac

Download **Ethanol-Mac.zip** for Apple silicon and macOS 14+. Expand it in a new folder and open **Ethanol.app**. The ZIP includes Python. This preview is ad hoc signed and has no Apple notarization. Read [Before you run Ethanol](docs/review.md) first.

1. Choose **Files** to browse offline. Drop a folder with `.rpf` archives onto Setup and select **Browse files**.
2. Choose **Online** to set up both modes, or **Story** to play offline. Both require macOS 15+ and 16 GB of memory or more with WinMac. Drop your complete game folder and `game_scarlett_master.exe` together. If Scarlett is already in the folder, drop just the folder. Ethanol checks the files and downloads [WinMac 0.1.22](https://github.com/sahib453/WinMac/releases/tag/v0.1.22) from GitHub (62 MB).
3. Save [Apple’s Game Porting Toolkit 4.0 beta 4](https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit%204.0%20beta%204) in Downloads. Setup detects the image. Choose **Install WinMac**, then review any prompts. For Story, choose **Open launcher → Play**. Allow 4 GB free plus space for game data, shaders and saves. Rosetta 2 is required. **Try GPTK 3** uses a separate experimental install if you already have the 3.0 image. See [the setup guide](docs/setup.md#3-install-winmac) before switching.
4. In **Online**, select **Download** for the VI:MP clients and Mac menu helper (32 MB). Choose **Open Online**, leave the client on **Auto**, select a server you trust and confirm **Join**. The first launch prepares shaders. Press Return or controller A at the start screen. An existing legacy Online setup stays selected until you choose **Setup → Online → Engine → Use WinMac**.

Click **Copy AI prompt** in any tab for a checklist of the remaining steps. See the [illustrated setup guide](docs/setup.md) for all selections, controls and troubleshooting.

> [!IMPORTANT]
> WinMac comes directly from its developer. Apple handles toolkit downloads, sign-in and approvals. The WinMac preview ZIP contains no game, engine, shaders, user profiles or VI:MP binaries. Existing engine selections stay in place until you change them.

## What you can do

| Window | Features |
|---|---|
| Launcher | Choose resolution, MetalFX scale, frame generation and FPS display for Story. Legacy engines have separate controls. |
| Game Files | Search the selected folder, inspect RPF9 header fields and preview supported loose text, images, audio and video. Archive contents stay packed. |
| Online | Search VI:MP listings and choose Auto, Stable or Beta. Online uses a separate profile with Story mods and voice off. Server support varies. |

## Online privacy

Saved names are hidden when the join window opens. Saving a new name and keeping a list of recent servers are optional. The launcher asks VI:MP to disable current and previous session log uploads. **Joining still shares your public name and network address with the server.** Check [Online privacy and local data](docs/review.md#online-play) before joining.

## Performance on the M5

With **WinMac, GPTK 3 and VI:MP Stable**, this M5 averaged **26.4 FPS over 60.2 seconds** near spawn on a public server reporting 20/64 players. That run used a prepared shader cache, 720p, MetalFX at 67% and full requested street density. Initial shader compilation caused severe stalls. Read the [WinMac test notes](docs/performance.md#winmac-online-preview) before switching.

The table below describes the **legacy engine**. We measured the earlier runs on a 10-core GPU M5 MacBook Pro with 32 GB of unified memory. They used 720p windowed output, 67% MetalFX scale and no frame generation.

| Earlier local test | Average FPS | Conditions |
|---|---:|---|
| Story · NORMAL | 28.1 standing, 25.3 sprinting | 50% people and traffic |
| Online · on foot | 28.25 | 111.9 seconds near spawn in a populated session |
| Online · driving | 21.8 | 20.57 seconds in a locally hosted server test with one player at full density |

**30 FPS is the target.** The short driving test does not establish a steady 30 FPS in busy public sessions. The [full measurements](docs/performance.md) explain the sample sizes, frame times and differences between runs. Those legacy runs predate this release.

### Frame generation in Story

A separate matched test on 22 December used the same 720p output, MetalFX at 67% and 50% population for both presets.

| Setting | Standing, rendered FPS | Sprinting, rendered FPS | Slowest sprint interval |
|---|---:|---:|---:|
| NORMAL · Off | 30.8 | 28.3 | 26.0 |
| FLUID · 2× | 29.7 | 26.7 | 23.2 |

At 26.7 rendered FPS, one additional frame per rendered frame would give roughly **53 FPS of displayed motion**. This is a calculated estimate. We did not measure actual display output or input latency. Online keeps generation off. The [detailed tests](docs/performance.md) also compare FSR, MetalFX and 1080p runs.

## Build from source

Use a logged-in Apple silicon Mac with Xcode Command Line Tools and Python 3.12–3.14 installed in the standard python.org framework or a versioned Apple silicon Homebrew location. Clone the repository, then run these commands from its root.

```bash
./build.sh
./check.sh
open build/Ethanol.app
```

The default source build uses a separate Python installation. To create a self-contained client like the ZIP, follow [the bundled Python build](docs/python-runtime.md). The build produces `build/Ethanol.app` and leaves installed apps alone. For another build, use a fresh folder with `./build.sh build/second` and `./check.sh build/second/Ethanol.app`. Set `PYTHON` for the test runner if your shell’s `python3` points to an older version.

The checks exercise the launcher, setup, downloads with test data, server selection and two complete trips through Game Files. They use synthetic files and require no game or network connection. They do not measure gameplay or join a server.

## Project details

* [Setup, controls, storage and troubleshooting](docs/setup.md)
* [Performance and test conditions](docs/performance.md)
* [Architecture, viewer API, runtime checks, Online version routing and log locations](docs/architecture.md)
* [Network activity, privacy, server risks and limitations](docs/review.md)
* [Bundled Python version, digest and dependency notices](docs/python-runtime.md)
* [GPL-3.0 licence](LICENSE) and [third-party credits](THIRD_PARTY.md)

Ethanol is an independent community client. Keep game data, personal logs and player information out of bug reports.
