# Set up Ethanol for Mac

**Version 2.5.1 · Apple silicon · macOS 14 or later**

| Choose a tab | What you need | Where you finish |
|---|---|---|
| **Files** | A local folder with one or more readable `.rpf` archives | Browse files |
| **Story** | Complete local game, Scarlett and Apple’s Game Porting Toolkit 4.0 beta 4. Setup downloads WinMac for you. | Open launcher |
| **Online** | The same Story files and WinMac install, plus **Download** for VI:MP. Ethanol creates a separate Online profile. | Open Online |

The [Mac ZIP](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.5.1) includes Python. Files works offline. **Automatic WinMac installation** targets Apple silicon, macOS 15+, 16 GB of memory or more and Rosetta 2. Allow 4 GB of free space for setup, plus space for game files, shaders and saves. The launcher and Files still support macOS 14.

## Install the client

1. Download **Ethanol-Mac.zip** from the release. GitHub’s “Source code” archives are for developers. To check the download, save **SHA256SUMS.txt** beside the ZIP and run `shasum -a 256 -c SHA256SUMS.txt` in that directory. Look for `Ethanol-Mac.zip: OK`.
2. Expand the ZIP with Finder. Place **Ethanol.app** in a new folder. Keep older copies, especially if you plan to import their engine. Quit any other running Ethanol client before changing shared setup files.
3. Open the app. This preview is ad hoc signed and has no Apple notarization. If macOS blocks it, check the [privacy and compatibility notes](review.md) and [Apple’s guidance](https://support.apple.com/en-us/102445). Leave system protections enabled. You can also [build from source](../README.md#build-from-source).
4. Choose **Story**, **Online** or **Files**. Ethanol skips completed steps. Click any step above the central panel to review it or change a selection. **Finish later** returns to the launcher. **File → Setup** (⌘,) reopens it.

<img src="images/setup.png" width="600" alt="The first Story step accepts a dropped folder or a selection in Finder">

**Want guided setup?** Choose the tab you want, click **Copy AI prompt** and paste the checklist into an assistant you trust. It lists remaining steps, keeps paths and account details out of the text, and leaves approvals and starting the game to you. Copying sends nothing by itself.

## Connect your files

### 1. Game folder

In Story or Online you can drop the game folder and Scarlett together, in either order. The checkbox controls the automatic 62 MB download from GitHub. Turn it off to prepare files offline.

Drop the folder containing your `.rpf` files on the central panel or click **Choose folder**. You can also select the parent of the `App` folder, or drop an individual `.rpf` to connect its containing folder. Keep the drive connected. Select a dedicated game folder because the viewer lists other files inside it too.

For **Files**, select **Browse files**. The browser reads the directory and public RPF9 header fields. It previews supported loose text, images, audio and video. Archive contents stay packed. Press ⌘F to search and ⌘1 to return. You can stop here.

<details>
<summary>See Files when a folder is connected</summary>

<img src="images/files-ready.png" width="560" alt="Files ready to browse in light mode">

</details>

For **Story** or **Online**, Setup looks for `common.rpf`, `data.rpf`, `audio.rpf`, `levels.rpf`, `shaders.rpf`, `textures.rpf` and `script.rpf`. If it names a missing file, select the complete folder or reconnect its drive. The checks cannot establish whether the game is complete or compatible.

### 2. Scarlett

Ethanol looks for `game_scarlett_master.exe` beside the archives. If this step remains visible, drop your existing executable into Setup or click **Choose Scarlett**. Only use files you trust. Changing folders can clear a previous executable selection.

### 3. Install WinMac

For both modes, start with **Online**. Your selections carry over to Story. If you already finished Story with WinMac, go straight to [step 5](#5-online). Keep an existing legacy setup if you prefer. You can switch with **Setup → Online → Engine → Use WinMac** and confirm the installed copy. Both WinMac modes share your toolkit choice.

Ethanol checks the game folder for the required archives and three companion libraries (`XboxBvhBuilder.dll`, `libHttpClient.GDK.dll` and `Bink2Scarlett.dll`). Keep the full original layout, including metadata and data folders. If a library is missing, reconnect your complete game installation. Never substitute DLLs from unrelated downloads.

1. With **Download WinMac** enabled, Setup downloads and verifies [WinMac 0.1.22 and its Wine engine](https://github.com/sahib453/WinMac/releases/tag/v0.1.22) as soon as both inputs are connected. This download contains no game. Installation waits for you.
2. Select **Get from Apple**, complete Apple’s sign-in if requested and save **Game Porting Toolkit 4.0 beta 4** in Downloads. The filename should be `Game_Porting_Toolkit_4.0_beta_4.dmg`. Ethanol watches for it. If you have the image elsewhere, use **Choose DMG**. This build checks the exact image version.
3. Choose **Install WinMac**. This also downloads either missing package if automatic download was off. Review system prompts and allow the installation to finish. You can eject the Apple images afterwards. If Rosetta is missing, follow [Apple’s installation instructions](https://support.apple.com/en-us/102527) and retry.
4. In Online, continue to [step 5](#5-online). In Story, choose **Open launcher** and **Play**. The first launch may spend several minutes preparing shaders. Press Return yourself at the start screen. Use **F10** for in-game options. The launcher requests full population, traffic and draw distance, with Story mods off. Frame generation requires macOS 26+ and scaling. Change the engine FPS display before launch or use F10 while playing.

<img src="images/story-engine.png" width="560" alt="Story engine step with the Apple toolkit download and disk image options">

**Already have GPTK 3.0?** Choose **Try GPTK 3** on the Engine step to use Apple’s original 3.0 image instead. Both paths reached the start screen in isolated M5 tests. That result does not compare game performance. [WinMac recommends 4.0 beta 3 or newer](https://github.com/sahib453/WinMac/blob/v0.1.22/docs/macos.md) and warns of possible startup and graphics issues with 3.0. Ethanol supports the exact **4.0 beta 4** image on the default path. If 3.0 stalls, choose **Setup → Story → Engine → Try GPTK 4**. You can keep both installations. Each needs its own free space, saves and shader cache.

WinMac keeps its own saves and settings under `~/Library/Application Support/Ethanol/Library/WinMac-0.1.22/target/wineprefix-play`. For the experimental version, look under `WinMac-0.1.22-GPTK3` instead. A previous engine’s saves remain separate. Use **Setup → Story → Engine** to switch engines. The legacy Story menu stays off. Online uses a different Wine profile and shader cache from Story, even on the same toolkit.

### 3a. Optional legacy engine for either mode

Skip steps 3a and 4 when using WinMac. The legacy route requires a trusted Engine folder and the separate Mac runtime in step 4.

- **Use existing** appears when Setup recognizes a prior engine in your Ethanol library. Review the path before confirming.
- **Choose engine** accepts a trusted writable Engine folder, its direct parent or a supported older portable Ethanol app. You can also drop the folder or app on the panel.
- Confirm **Use engine** to connect a folder in place. **Import engine** copies a compatible older app’s embedded engine to a new folder under Application Support and leaves the original intact. The new client ZIP contains no engine to import.

<details>
<summary>Engine selection and expected folder layout</summary>

<img src="images/engine.png" width="560" alt="The engine step after detecting a game folder and Scarlett">

```text
Engine/
  run_with_eb_shim.sh
  kit/macos/common_m5.sh
  build/d3d12_eb_shim.dll
  build/vodka_eb_launch.exe
  ethanol/runtime/vodka.exe
  ethanol/runtime/shader-replace/
  ethanol/native/ethanol_boost.dylib
  ethanol/native/ethanol_sound.dylib
  ethanol/native/ethanol_window.dylib
  ethanol/menu/mods/                optional Story menu
```

Keep the engine’s other dependencies together. A recognized layout is only a basic check. Never fill gaps with unrelated binaries. If you lack optional Story menu files, switch **Menu** to **Off** in the launcher.

</details>

### 4. Runtime for the legacy engine only

Keep at least **3 GiB free** for installation, plus space for the disk image, game, engine, shader caches and saves. Close the game first.

1. Choose **Get from Apple**. Sign in if prompted and save **Game Porting Toolkit 3.0** to Downloads. If you already have the original 3.0 disk image or its inner **Evaluation environment for Windows games 3.0** image, use **Choose DMG** or drop the image here.
2. Review the Microsoft Windows SDK license. Only tick the agreement if you accept it, then choose **Install**.
3. Review any macOS, Apple licence or Rosetta prompts yourself. Leave the images mounted. Ethanol uses D3DMetal 3.0 from the Apple image, downloads Wine 11 and SDK components and prepares separate Story and Online profiles.
4. Wait for the next step or **Ready for Story**. Eject the images after the installer finishes. Choose **Open launcher** for Story.

<details>
<summary>See the Mac runtime step</summary>

<img src="images/runtime.png" width="560" alt="The Mac runtime step offers an existing DMG or Apple’s download page">

</details>

### 5. Online

This step appears in **Online**. WinMac uses the same game folder and Scarlett as Story. Leave the game connected while playing. Select **Download** to fetch about 32 MB from VI:MP. Ethanol checks the Stable and Beta clients and the Mac menu helper against known release checksums. When the checkmark appears, choose **Open Online** to open the server list. To recheck your files, click the Online progress step and select **Verify**. The installer preserves conflicting files and reports the error.

<img src="images/winmac-online.png" width="560" alt="The Online tab with Game folder, Scarlett and Engine checked and the VI:MP Download button">

The first WinMac join prepares shaders in a separate Online cache. This can take several minutes. Let it finish before pressing Return in the game. If you need to cancel, use **Hold to Quit**. A new Online profile may show first-run prompts. Review those in the game. Subsequent joins reuse this profile. See [WinMac test notes](performance.md#winmac-online-preview).


## Play and stop with the legacy engine

Choose **NORMAL** under **Preset**, set **Picture** to **Window** and click **Play**. Return also starts the game from the launcher. Allow time for shader compilation. The queue can grow again as the game discovers more work. For measured frame rates and preset tradeoffs, see [Performance on the M5](performance.md).

| Control | Action |
|---|---|
| ⌘2 / ⌘3 | Open Game Files / Online |
| ⌘4 | Toggle the FPS counter while the launcher has focus |
| M or F4 | Open the optional Story menu in the game |
| Tab / F2 | Search / mark a favourite in that menu |

Save your progress before using **Hold to Quit** in the launcher. Wait for the session to close before starting another game or changing Setup.

## Join a community server

1. Open **Online** to fetch the public VI:MP directory. Search by name, address or version. **Refresh** (⌘R) updates the directory. **Find a server** selects a suggested open listing with players and space. Selecting a row does not connect.
2. Leave **Client** on **Auto**. It picks Beta (0.4.1-beta.2) for listed beta 1 and beta 2 sessions and Stable (0.4.0) otherwise. Choose **Stable** or **Beta** manually if required. Newer versions may be incompatible.
3. Choose **Join**. Check the destination and choose a public name of 2–20 characters using A–Z, a–z, digits, underscores or hyphens. An existing saved name stays hidden until you click **Show**. Leave the field unchanged to use it or type another name. **Only join servers you trust.** The server receives your IP address and player name and can send scripts. Confirm with **Join server**.
4. Press **Return** or controller **A** at the game’s start screen. **Joined** means the server welcomed you. **In game** means the client also reported a spawn. If you see **Joined · No freeroam spawn**, check for a server-specific menu. You can also leave and choose another server. If the server menu closes unexpectedly, check the status before trying another listing.

Online uses the launcher’s picture, resolution and upscaling settings. Voice, frame generation and Story mods stay off. Directory counts can change before you join.

## If something stalls

| Symptom | What to check |
|---|---|
| Python missing or Game Files won’t open | Use the prebuilt 2.5.1 ZIP. Only the default source build needs a separate Python installation. Quit and reopen Ethanol. Reconnect the drive and select the folder again. |
| Browsing works but Play does not | Check Scarlett and your complete game folder. Follow step 3 for WinMac or steps 3a–4 for the legacy engine. |
| WinMac won’t install | Confirm that the selected toolkit matches your Apple image, then check Rosetta, macOS 15+, 16 GB of memory and 4 GB free. Retry with **Install WinMac**. Keep the existing installation and saves. |
| Legacy runtime won’t install | Confirm the Apple image is version 3.0, open it in Finder and check for pending prompts. Check free space and internet access. |
| Online returns to Setup | Check the selected engine and use **Verify** in step 5. WinMac creates the Online profile on first join. A legacy engine needs the runtime from step 4. |
| Join is disabled | Wait for refresh to finish. Choose a listing with space and no lock. **Missing** means the selected client is unavailable. |
| Join fails | **Version** indicates a client mismatch. **Maps** requires a separate map download flow. **Blocked** means the server rejected the Mac graphics driver. **Declined** means the server refused the connection. Choose a compatible server. |

## Storage and privacy

Ethanol remembers the folders you choose. **Remember name on this Mac** is off for a new player. Uncheck it and confirm a join to remove a previously saved launcher name. Cancel leaves it untouched. Your public name is visible to the server and can appear in the game and logs.

**Remember servers** is off by default. Turn it on to use recent join results for suggestions. Turning it off hides existing results and stops recording new ones. It does not erase older records.

Runtime files, Story data, Online sessions and caches live under `~/Library/Application Support/Ethanol/`. Online reuses its own settings and shader cache between sessions. Logs are also written under `~/Library/Logs/Ethanol/`. Logs can contain paths, player names and addresses. Redact those details before sharing an error report.

**Copy AI prompt** puts a setup checklist on the clipboard. Review it before sharing it with an assistant. Copying alone sends nothing. Keep sign-ins, agreements and macOS approvals under your control.
