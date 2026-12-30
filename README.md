# Ethanol Integrated for Mac

**v2.4.3 preview · Apple silicon · macOS 14 or later**

[**Download Ethanol-Mac.zip**](https://github.com/leonardstalmach-eng/Ethanol/releases/download/v2.4.3/Ethanol-Mac.zip) · [Install and set up](docs/setup.md) · [Privacy and limitations](docs/review.md) · [M5 test results](docs/performance.md)

Ethanol brings the GTA VI launcher, engine, file viewer and community server browsers into one Mac app. **The engine is built in.** To play, bring your own complete game folder, Scarlett executable and Apple Game Porting Toolkit 3.0 disk image. You can browse local files offline with just a folder of archives.

![Ethanol Integrated launcher with Story suspended](docs/images/paused.png)

*Story stays in memory while suspended. Save in game before quitting. The preset’s FPS label comes from earlier tests.*

## Quick Resume in 2.4.3

This update fixes a Story crash after suspension. Ethanol now waits for the GPU to finish its work before pausing. To update from 2.4.2, resume any held session, save in game and quit the game and launcher before opening the new app.

In Story, choose **Suspend Story** and **Resume Story** from the launcher or Dock menu. You can also press **⇧⌘R** with Ethanol in front. The session stays in RAM. Quitting the game or restarting your Mac ends the session. Quick Resume is unavailable in Online.

## First launch

1. Unzip **Ethanol-Mac.zip** and open **Ethanol Integrated.app**. The preview is ad hoc signed and has no Apple notarization. [Review the download](docs/review.md) before opening it.
2. In **Story**, drop your game folder onto Setup. If Scarlett is elsewhere, drop both together or click **Choose Scarlett**.
3. Choose **Get from Apple** for Game Porting Toolkit 3.0, or **Choose DMG** if you have it. Review the licenses and choose **Install**. Setup verifies the image and installs Wine 11 and the required runtime components. Play requires Rosetta 2.
4. Choose **Open launcher**, review the settings and click **Play** when ready.

**Just browsing?** Choose **Files**, drop a folder with an `.rpf` file and select **Browse files**. You can inspect RPF9 headers and preview supported loose media. Audio and video inside packed archives stay packed.

**Need a hand?** Click **Copy AI prompt** in Setup. Review the checklist before pasting it into your preferred assistant. The button copies text locally. It leaves approvals, launching and joining to you.

## Community multiplayer

| Client | Where to start | What to expect |
|---|---|---|
| VI:MP | **Setup → Online → Download** | Optional Stable and Beta clients. **Open Online** shows community servers. Auto selects a client by the advertised version. |
| FasterMP | **File → FasterMP… → Browse servers** | Separate optional download. The browser lists protocol 11 servers. **The host timed out before joining on the test M5.** |

Community servers can see your IP address and player name and can supply code or pages. [Review the risks before joining](docs/review.md#online-play). These clients are independent of Rockstar’s online services.

## What was tested

On an M5, a test build with the same renderer and suspension code passed **five consecutive Story pauses and resumes in the city**. The longest pause lasted 42.56 seconds. [See the timings and test limits](docs/performance.md#story-quick-resume).

Earlier M5 builds averaged **28.25 rendered FPS** on foot near spawn in a populated Online session and **21.8 FPS** in a short driving test on a server with one player. The tests used different scenes. **30 FPS is a target.** See [performance and frame generation](docs/performance.md) for settings, sample lengths and the difference between rendered rates and estimated display output.

> Looking for the separate [WinMac v2.5.1 preview](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.5.1)? It uses a different engine and setup. This integrated build runs on its own.

## Project notes

- [Setup, controls and troubleshooting](docs/setup.md) · [Data, downloads and limitations](docs/review.md)
- [How the app works](docs/architecture.md) · [Build from source](docs/build.md) · [Bundled Python](docs/python-runtime.md)
- [GPL-3.0 license](LICENSE) · [Third-party notices](THIRD_PARTY.md)

The integrated engine is a modified rebuild of VODKA 0.9.0. Ethanol is an independent community project. The download excludes the game, Scarlett, personal profiles, Wine, Apple’s toolkit and multiplayer clients. Use only files and services you have permission to use.
