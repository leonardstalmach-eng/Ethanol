# Set up Ethanol Integrated

**v2.4.3 preview · Apple silicon Mac · macOS 14 or later**

| I want to… | Start here | Bring |
|---|---|---|
| Look inside my game folder | [Files](#browse-files-offline) | A folder containing at least one readable, nonempty `.rpf` file |
| Start the game | [Story](#set-up-story) | Complete game folder, Scarlett executable, Rosetta 2 and Game Porting Toolkit 3.0 |
| Browse and try VI:MP | [Online](#add-vimp) | Story requirements and an optional download of about 32 MB |
| Check FasterMP listings | [FasterMP](#try-fastermp) | Internet access for the directory. Launch tests also require Story setup and a separate 21 MB download. |

Intel Macs are unsupported. The app targets macOS 14 and later. Individual runtime components may have additional requirements. Keep your older app and back up your saves before testing.

## Updating from 2.4.2

Resume any suspended Story session, save in game, then quit the game and Ethanol. Keep your older app in a separate folder. Open the complete 2.4.3 app so the launcher and engine match. It uses the same Integrated settings and runtime location. Avoid running two copies at once.

## Install the app

1. Download [Ethanol-Mac.zip](https://github.com/leonardstalmach-eng/Ethanol/releases/download/v2.4.3/Ethanol-Mac.zip). For an integrity check, save **SHA256SUMS.txt** from the [same release](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.4.3) alongside it. In Terminal, run `grep "  Ethanol-Mac.zip$" SHA256SUMS.txt | shasum -a 256 -c -` in that folder and look for `Ethanol-Mac.zip: OK`. Stop if it fails.
2. Double-click the ZIP in Finder. Keep **Ethanol Integrated.app** intact and open it. This preview is ad hoc signed and unnotarized. See [review notes](review.md) if macOS blocks it.
3. Pick **Files**, **Story** or **Online**. Setup skips completed steps. Click a step to review it or use **Finish later**. Return through **File → Setup…** (⌘,) when the game is closed.

The ZIP includes Python and the engine. All selections are local to this edition. To get instructions specific to the current tab, click **Copy AI prompt**. Check your clipboard before sharing it with an assistant.

## Browse files offline

Choose **Files**. Drop the folder, one of its `.rpf` files or the parent of its `App` folder, or click **Choose folder**. Pick a dedicated game folder because the viewer lists other visible files under it too.

Click **Browse files**. Use ⌘F to search and ⌘1 to return. The viewer reads RPF9 header fields and can preview supported loose text, images, audio and video. Selecting `audio.rpf` shows archive information. Individual tracks inside it are unavailable. This mode needs neither Scarlett nor the Mac game runtime.

## Set up Story

### Connect the folder and Scarlett

1. Choose **Story**. Drop your game folder on the panel or click **Choose folder**. Keep the drive connected.
2. Setup looks for `game_scarlett_master.exe` next to the archives. If stored separately, drop it together with the folder or click **Choose Scarlett** when prompted. Check the selection if you switch game folders.
3. Setup checks the built-in engine automatically. If you see **Engine needs repair**, use a fresh copy from the release. You can still browse files.

For play, Setup checks for `common.rpf`, `data.rpf`, `audio.rpf`, `levels.rpf`, `shaders.rpf`, `textures.rpf` and `script.rpf`. Passing this check confirms the expected files are present. It cannot verify the game version or guarantee compatibility.

### Install the Mac runtime

Allow **at least 3 GiB free** for installation plus room for the Apple image, game, saves and shader caches. Use an internet connection and have Rosetta 2 available.

1. Click **Get from Apple** and sign in to Apple if requested. Save **Game Porting Toolkit 3.0** in Downloads. If you already have the original 3.0 image or its inner **Evaluation environment for Windows games 3.0** image, use **Choose DMG** or drop it onto Setup.
2. Read the Microsoft Windows SDK license. If you accept it, tick the agreement and choose **Install**. Handle any Apple, Rosetta or macOS prompts yourself.
3. Leave the images mounted while Setup verifies the selected image, obtains D3DMetal 3.0, downloads Wine 11 and the required SDK components, and prepares Story and VI:MP profiles. You can eject the images once installation finishes.
4. Click **Open launcher**. Start with **NORMAL** and **Window**, then press **Play**. Shader preparation can take time. The queue may grow as the game discovers new work.

### Launcher shortcuts

| Key | Action |
|---|---|
| ⌘1 | Show the game, or return to the launcher from Game Files |
| ⌘2 | Open Game Files |
| ⌘3 | Open Online |
| ⌘4 | Toggle the FPS counter while the launcher has focus |
| ⌘5 | Open FasterMP |
| ⇧⌘R | Suspend or resume Story when available |

In Story, use the launcher or Dock menu to suspend and resume. Wait for **Held in memory** before resuming. If the graphics queues are busy and Ethanol cancels a pause, wait for the scene to settle and try again. Quick Resume is unavailable in Online.

Save before using **Hold to Quit**. Suspension keeps the process alive and cannot replace a save. Allow a session to close before changing Setup or starting another one.

## Add VI:MP

1. Open **File → Setup… → Online**. Complete any remaining Story requirements. Click **Download** to install Stable, Beta and the Mac page helper. The installer verifies the files. **Verify** on the completed client step checks them again.
2. Select **Open Online**. Leave **Auto** selected and search the server browser. Check the server’s rules and trustworthiness before continuing.
3. Select a compatible server with a free slot. Confirm your public player name only when ready to join. Remembering a name and recording recent server results are optional.

VI:MP uses a separate profile with Story add-ons and voice disabled. Server availability and compatibility vary. A welcome message alone cannot establish that the game is playable.

## Try FasterMP

Use **File → FasterMP…** or the **FasterMP** tab under Online. **Browse servers** requests public listings before installing anything. Search by name or address. Full servers are unavailable for selection.

**Download FasterMP** installs the optional client. It has its own profile and works independently of the VI:MP download. Selecting a server changes the launch action to **Join**. Without a selection, **Play FasterMP** can reconnect to a previous server. Review the confirmation before proceeding.

**Experimental.** The host timed out before joining on the M5 test system. The in-game F8 browser depends on successful startup. If startup stalls, close the session before returning to Story or VI:MP. See [Online privacy](review.md#online-play).

## If a step stops

| Symptom | Next check |
|---|---|
| No archives or Scarlett found | Reconnect the drive. Choose the folder directly containing the archives, then reselect Scarlett if necessary. |
| Toolkit rejected | Use the original Apple 3.0 image or its inner evaluation image. Recheck free space and any pending agreements. |
| Runtime or Online profile already exists or is incomplete | Keep existing data intact. Check [local storage](architecture.md#local-storage) and restore a known-good backup if available. |
| Multiplayer file verification fails | Use **Verify** where offered. If the release has changed or a file conflicts, stop and check for a matching Ethanol release. |
| Server refuses the client | Check its supported build and rules. Respect the refusal. Choose a compatible server. |

For a useful bug report, include the app version, macOS version, mode and failing step. [Remove private information](review.md#local-data) before sharing any details.
