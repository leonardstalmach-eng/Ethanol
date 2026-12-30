# Set up Ethanol for Mac

**Version 2.3.9 · Private review build**

Requires an Apple silicon Mac running macOS 14 or later.

| What you want to do | What you need |
|---|---|
| Browse Game Files | Python and step 01 |
| Play Story | Python and steps 01–04 |
| Join an Online session | Python and steps 01–05 |

The ZIP contains the Mac client. You supply your own game files and, for play, a compatible Ethanol engine. You can review the file browser without either an engine or the Mac runtime.

## Install the client

1. Download **Ethanol-Mac.zip** from the [review release](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.3.9). Expand the ZIP in Finder. Keep any existing Ethanol app and place the review copy in its own folder.
2. Install **Python 3.12, 3.13 or 3.14** if needed. Use the default framework installation from [python.org](https://www.python.org/downloads/macos/) or a versioned Homebrew interpreter such as `/opt/homebrew/bin/python3.14`. No additional Python packages are needed.
3. Open **Ethanol.app**. This build is ad hoc signed and has no Apple notarization. If macOS blocks it, verify the release with the person who shared it before proceeding. Leave system security settings in place.
4. Open **File → Setup** (⌘,) if Setup is not already visible. You can choose **Finish later** and return here between sessions.

<img src="images/setup.png" width="600" alt="Five steps in Ethanol Setup, with Copy AI prompt above the folder picker">

**Want help with setup?** Click **Copy AI prompt** and paste the checklist into an assistant that can use your Mac. To include multiplayer instructions, open **Online** first and copy the prompt from the Setup window it opens. The prompt describes missing steps without copying your paths, logs or account details.

## Connect your files

### 01 · GTA VI folder

Click **Choose** and select the extracted folder containing the `.rpf` archives. If they are inside a folder named `App`, selecting its parent also works. Keep the drive connected.

**Browse files** becomes available with one readable archive. Select a file to see its size, public RPF9 header fields or a supported preview. The browser can preview supported text, image, audio and video files stored outside archives. It does not unpack archives. Browsing runs locally and leaves your files unchanged. Use ⌘F to search and ⌘1 to return to the launcher.

### 02 · Scarlett executable

Setup looks for `game_scarlett_master.exe` beside the archives. If the row has no checkmark, choose that file manually. Play also checks for readable copies of `common.rpf`, `data.rpf`, `audio.rpf`, `levels.rpf`, `shaders.rpf`, `textures.rpf` and `script.rpf`. Passing these checks does not verify the entire game.

### 03 · Ethanol engine

Click **Choose** and select your existing, unpacked portable **Engine** folder. It must be writable. Ethanol runs code from this folder, so use only a copy you trust. Setup has no engine download.

To identify the right folder, look for these items inside it.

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

Select the folder containing the script. Keep the original structure, native helpers and shader files together. If your engine lacks the optional menu files, set **Menu** to **Off** before playing.

### 04 · Mac runtime

Allow at least **3 GB free** for installation, plus space for your game, engine, shader caches and saves. Close the game first.

1. Choose **Get from Apple**. Sign in if prompted and save **Game Porting Toolkit 3.0** to Downloads. If you have the original toolkit or its **Evaluation environment for Windows games 3.0** disk image, use **Choose DMG…** instead.
2. Review the Microsoft Windows SDK license. Tick the agreement only if you accept it. Choose **Install** if installation hasn’t started automatically.
3. Review any Apple or Rosetta prompts yourself. Keep the disk images mounted while Setup installs D3DMetal 3.0, downloads Wine 11 and the SDK components, and prepares separate Story and Online profiles.
4. Wait for **Installed** before ejecting the images. For Story, choose **Go to launcher**. If you see **Finish later**, check steps 01–03 again.

### 05 · Online (optional)

Select **Download** to fetch about **32 MB**. Setup checks both official VI:MP clients and the official Mac menu helper against the file checksums built into this release. **Verify** checks the installation again and fetches missing files. Skip this step for Story.

## Play and stop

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
3. Choose **Join**. Check the destination and choose a public name of 2–20 characters using A–Z, a–z, digits, underscores or hyphens. **Only join servers you trust.** The server receives your IP address and player name and can send scripts. Confirm with **Join server**.
4. Press **Return** or controller **A** at the game’s start screen. Look for **Joined** or **In game** in the Online window and wait for your character to appear. If the server menu closes unexpectedly, check the status before trying another listing.

Online uses the launcher’s picture, resolution and upscaling settings. Voice, frame generation and Story mods stay off. Directory counts can change before you join.

## If something stalls

| Symptom | What to check |
|---|---|
| Python missing or Game Files won’t open | Check the Python version and installation location above. Quit and reopen Ethanol. Reconnect the drive and select the folder again. |
| Browsing works but Play does not | Check steps 02–04, the required archives and write access to the engine folder. |
| Runtime won’t install | Confirm the Apple image is version 3.0, open it in Finder and check for pending prompts. Check free space and internet access. |
| Online returns to Setup | Check the runtime and use **Verify** in step 05. If the Online profile is missing, report it and keep your working Story profile intact. |
| Join is disabled | Wait for refresh to finish. Choose a listing with space and no lock. **Missing** means the selected client is unavailable. |
| Join fails | **Version** indicates a client mismatch. **Maps** requires a separate map download flow. **Blocked** means the server rejected the Mac graphics driver. **Declined** means the server refused the connection. Choose a compatible server. |

## Storage and privacy

Ethanol remembers folder selections and your public name on this Mac. Runtime files, Story data, Online sessions and caches live under `~/Library/Application Support/Ethanol/`. Online reuses its own settings and shader cache between sessions. For seven days the server list uses local join history to show which sessions worked on this Mac. Logs are also written under `~/Library/Logs/Ethanol/`. Logs can contain paths, player names and addresses. Redact those details before sharing an error report.

**Copy AI prompt** puts a setup checklist on the clipboard. Review it before sharing it with an assistant. Copying alone sends nothing. Keep sign-ins, agreements and macOS approvals under your control.
