# Ethanol for Mac

Launch GTA VI with a compatible local engine, inspect your files and browse VI:MP servers from one Apple silicon app.

**[Download 2.4.1 for Mac](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.4.1)** · [Setup guide](docs/setup.md) · [M5 performance](docs/performance.md) · [Technical guide](docs/architecture.md) · [Privacy and limitations](docs/review.md)

<img src="docs/images/launcher.png" width="840" alt="Ethanol in dark mode with the Normal preset, 720p output, MetalFX at 67 percent and frame generation off">

*Launcher preview with sample session data. The measured results are below.*

## First launch

Download **Ethanol-Mac.zip** for Apple silicon and macOS 14+. Expand it in a new folder and open **Ethanol.app**. The ZIP includes Python. This preview is ad hoc signed and has no Apple notarization. Read [Before you run Ethanol](docs/review.md) first.

1. Choose **Files** to browse offline. Drop a folder with `.rpf` archives onto Setup and select **Browse files**.
2. Choose **Story** to play. Ethanol looks for Scarlett and suggests a prior engine when available. Confirm your trusted engine, then follow the Mac runtime step. **Open launcher** leaves starting the game to you.
3. Choose **Online** to add VI:MP. Download the optional clients and Mac helper, open the directory and select a compatible community server. Confirm your public name before joining.

Click **Copy AI prompt** in any tab for a checklist of the remaining steps. See the [illustrated setup guide](docs/setup.md) for all selections, controls and troubleshooting.

> [!IMPORTANT]
> This is a client-only release. Playing requires both your own game and a separate, compatible Ethanol Engine. The client cannot create the engine from a game folder or Apple’s toolkit. The app and source tree exclude the game, engine, shaders, saves, profiles, media, caches and third-party client binaries.

## What you can do

| Window | Features |
|---|---|
| Launcher | Choose a preset, change display and upscaling settings, watch shader progress and toggle the compact FPS counter. |
| Game Files | Search the selected folder, inspect RPF9 header fields and preview supported loose text, images, audio and video. Archive contents stay packed. |
| Online | Search VI:MP listings and choose Auto, Stable or Beta. Online uses a separate profile with Story mods and voice off. Server support varies. |

## Online privacy

Saved names are hidden when the join window opens. Saving a new name and keeping a list of recent servers are optional. The launcher asks VI:MP to disable current and previous session log uploads. **Joining still shares your public name and network address with the server.** Check [Online privacy and local data](docs/review.md#online-play) before joining.

## Performance on the M5

We measured these runs on a 10-core GPU M5 MacBook Pro with 32 GB of unified memory. They used 720p windowed output, 67% MetalFX scale and no frame generation.

| Earlier local test | Average FPS | Conditions |
|---|---:|---|
| Story · NORMAL | 28.1 standing, 25.3 sprinting | 50% people and traffic |
| Online · on foot | 28.25 | 111.9 seconds near spawn in a populated session |
| Online · driving | 21.8 | 20.57 seconds in a locally hosted server test with one player at full density |

**30 FPS is the target.** The short driving test does not establish a steady 30 FPS in busy public sessions. The [full measurements](docs/performance.md) explain the sample sizes, frame times and differences between runs. They predate this review package.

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
