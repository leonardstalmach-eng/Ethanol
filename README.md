# Ethanol for Mac

Launch GTA VI with a compatible local engine, inspect your files and browse VI:MP servers from one Apple silicon app.

**[Download the Mac review build](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.3.9)** · [Setup guide](docs/setup.md) · [M5 performance](docs/performance.md) · [Build from source](#build-from-source)

<img src="docs/images/launcher.png" width="840" alt="Ethanol in dark mode with the Normal preset, 720p output, MetalFX at 67 percent and frame generation off">

*Launcher preview with sample session data. The measured results are below.*

## First launch

1. On an **Apple silicon Mac with macOS 14 or later**, expand `Ethanol-Mac.zip` into a new folder. Install [Python 3.12–3.14](https://www.python.org/downloads/macos/) if needed. The review app is ad hoc signed and has no Apple notarization.
2. Open **Ethanol → File → Setup** (⌘,). Choose the folder containing your `.rpf` archives. Select **Browse files** to try the read-only viewer now.
3. For **Story**, connect your Scarlett executable and your own trusted, writable **Ethanol Engine** folder. Use **Get from Apple** or **Choose DMG** to set up the Mac runtime. Follow the [five setup steps](docs/setup.md#connect-your-files) for exact file names and prompts.
4. For **Online**, select **Download** in Setup. Ethanol verifies VI:MP Stable and Beta and the Mac menu helper. Open **Online**, leave the client on **Auto**, choose a compatible server and review your public name before joining.

You can also click **Copy AI prompt** in Setup. Paste the checklist into an assistant you trust to walk through the steps that remain.

> [!IMPORTANT]
> This is a client-only release. Playing requires both your own game and a separate, compatible Ethanol Engine. The client cannot create the engine from a game folder or Apple’s toolkit. The app and source tree exclude the game, engine, shaders, saves, profiles, media, caches and third-party client binaries.

## What you can do

| Window | Features |
|---|---|
| Launcher | Choose a preset, change display and upscaling settings, watch shader progress and toggle the compact FPS counter. |
| Game Files | Search the selected folder, inspect RPF9 header fields and preview supported loose text, images, audio and video. Archive contents stay packed. |
| Online | Search VI:MP listings and choose Auto, Stable or Beta. Online uses a separate profile with Story mods and voice off. Server support varies. |

## Performance on the M5

We measured these runs on a 10-core GPU M5 MacBook Pro with 32 GB of unified memory. They used 720p windowed output, 67% MetalFX scale and no frame generation.

| Earlier local test | Average FPS | Conditions |
|---|---:|---|
| Story · NORMAL | 28.1 standing, 25.3 sprinting | 50% people and traffic |
| Online · on foot | 28.25 | 111.9 seconds near spawn in a populated session |
| Online · driving | 21.8 | 20.57 seconds in a local, single-player server test at full density |

**30 FPS is the target.** The short driving test does not establish a steady 30 FPS in busy public sessions. The [full measurements](docs/performance.md) explain the sample sizes, frame times and differences between runs. They predate this review package.

## Build from source

Use a logged-in Apple silicon Mac with Xcode Command Line Tools and one of the [supported Python installations](docs/setup.md#install-the-client). Clone the repository, then run these commands from its root.

```bash
./build.sh
./check.sh
open build/Ethanol.app
```

The build produces `build/Ethanol.app` and leaves installed apps alone. For another build, use a fresh folder with `./build.sh build/second` and `./check.sh build/second/Ethanol.app`. Set `PYTHON` for the test runner if your shell’s `python3` points to an older version.

The checks exercise the launcher, setup, downloads with test data, server selection and two complete trips through Game Files. They use synthetic files and require no game or network connection. They do not measure gameplay or join a server.

## Project details

* [Setup, controls, storage and troubleshooting](docs/setup.md)
* [Performance and test conditions](docs/performance.md)
* [GPL-3.0 licence](LICENSE) and [third-party credits](THIRD_PARTY.md)

Ethanol is an independent community client. Keep game data, personal logs and player information out of bug reports.
