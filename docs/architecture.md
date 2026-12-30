# Ethanol 2.5.1 architecture

Ethanol is a native Mac client for browsing a local folder and launching a downloaded or manually selected engine. **The Mac release contains the client and CPython 3.12. It includes no game files, engine, Wine installation, Apple toolkit or multiplayer clients.** Files can run independently. Story and Online execute code outside this repository under the current macOS account.

For the user-facing workflow see [Setup](setup.md). For interpreting frame rates see [Performance](performance.md).

## From setup to a running process

[main.swift](../Sources/main.swift) owns the launcher window and coordinates Setup, Game files and the server directory. [PortableSetup.swift](../Sources/PortableSetup.swift) computes the steps for the selected mode. Changing modes reuses completed prerequisites. The first incomplete step determines what Setup offers next.

| Mode | Required inputs | Process started by the client |
| --- | --- | --- |
| Files | Python and a folder with a readable, nonempty top-level RPF | A local Python file server and a WebKit view |
| Story with WinMac | Python, complete game data, executable, WinMac and Apple toolkit 4.0 beta 4 or 3.0 | Ethanol uses WinMac’s native Metal launch script with a dedicated Wine prefix |
| Legacy Story | Python, game data, executable, confirmed legacy engine and Mac runtime | Bash runs the selected engine’s launch script |
| WinMac Online | Same installation as WinMac Story, plus VI:MP clients and the Mac page helper | The Python session manager uses WinMac’s dedicated mod folder option and a separate Wine prefix |
| Legacy Online | Legacy Story prerequisites, a separate Online Wine profile, VI:MP clients and Mac page helper | The Python session manager stages one selected client and invokes the engine |

Setup checks the selected folder and its immediate `App` child. For play it looks for `common.rpf`, `data.rpf`, `audio.rpf`, `levels.rpf`, `shaders.rpf`, `textures.rpf` and `script.rpf`. The executable check requires the expected `game_scarlett_master.exe` filename, a readable nonempty regular file and an `MZ` prefix. These checks can detect a misplaced folder or missing file. They cannot establish completeness, game version, provenance or compatibility.

The app stores absolute paths in its preferences under `gameFolder`, `gameFile` and `clientEngine`. Moving a folder or disconnecting a drive can invalidate a previously working setup. The launcher passes the selected paths to child processes through arguments and environment variables. [Copy AI prompt](../Sources/SetupPrompt.swift) builds a checklist from setup state and writes it to the clipboard. Review the text before sharing it with another service.

## Automatic WinMac installation

[engine_setup.py](../engine_setup.py) pins the two [WinMac 0.1.22 release assets](https://github.com/sahib453/WinMac/releases/tag/v0.1.22) by URL, length and SHA-256. The prepare step writes only to the per-user `WinMac-Downloads` cache. With **Install WinMac**, the helper checks Rosetta and the local Apple 4.0 beta 4 image, verifies its nested image, checks the staged archives again and combines the prebuilt Wine, Metal bridge and launch tools with the Apple components. It verifies the D3DMetal and shared library signatures. Publication uses an exclusive rename into `Library/WinMac-0.1.22` under Ethanol support. The explicit GPTK 3.0 experiment uses a separately pinned image and the sibling directory `WinMac-0.1.22-GPTK3`. Both reuse the same verified downloads. Setup preserves existing installs and never launches the game.

[MetalStory.swift](../Sources/MetalStory.swift) invokes the upstream native Metal script with the selected executable as a separate argument. The game folder is provided via `WINMAC_GAME_DIR`. For split inputs it creates temporary links beside a link to the selected executable, so the engine can locate the title DLLs and manifest. They are removed at session end. Split Story launches skip the standalone shader scan. For Online the prewarmer sees the staged link to the shader archive beside the executable. The legacy engine, Online staging, saved Story data and WinMac Wine prefix are separate. The app reads WinMac frame summaries for live display and excludes these samples from gameplay averages because they lack city draw counts.

## Legacy engine selection and import

[EngineImport.swift](../Sources/EngineImport.swift) handles three cases.

- **Choose a folder.** Check the selected directory and its exact `Engine` child. A directly linked engine stays at its original location and must be writable. The app declines to attach a folder inside an application bundle in place.
- **Use an existing installation.** Look only at immediate children of Ethanol’s Library folder. Compare numeric build versions, prefer the newest valid candidate and fall back to an unversioned `Engine`. The suggestion still requires confirmation.
- **Import an older portable Ethanol app.** Check the legacy bundle identifier, application and executable names, numeric build, executable and embedded `Contents/Resources/Engine` layout. The source can be read-only. After confirmation, recheck the bundle and stage a copy under a unique temporary name. The copy traverses directories by file descriptor, refuses links and special files, and creates files exclusively. It validates the writable result before publishing `Engine-<build>-<UUID>` with an exclusive rename. The old application stays in place.

The engine layout check covers the launch script, runtime helper, graphics shim, Windows launcher, renderer, native libraries and a nonempty shader replacement directory. It does not authenticate the publisher, inspect every shader or guarantee that optional menu files exist. The app metadata check is not a signature check. A linked engine can change after selection. **Use an engine only if you trust its source and anyone who can modify it.** Neither discovery nor import runs the engine.

## File viewer and loopback boundary

[StudioWindow.swift](../Sources/StudioWindow.swift) starts [portable.py](../viewer/rpf9/portable.py) using the interpreter selected by Setup. Python runs with isolated imports, bytecode writes disabled and unbuffered output. The child receives the selected directory and a fresh session identifier. It binds to an ephemeral port on IPv4 loopback. The app checks the session’s health endpoint before loading the viewer in a nonpersistent WebKit data store.

| Request below the session URL | Result |
| --- | --- |
| `api/info` | Readiness marker |
| `api/files` | Folder name and recursive inventory of visible regular files |
| `api/files/inspect` | Metadata and a format-specific preview for a relative path |
| `api/files/media` | Supported local image, audio or video bytes, including byte ranges for seeking |

The server checks the loopback Host header and session prefix. It handles GET and HEAD requests. [The inventory](../viewer/rpf9/disk_inventory.py) skips hidden entries and symbolic links. Preview reads reject unsafe path components and open each component relative to a directory descriptor without following links. The native bridge checks the main frame, window, page URL and origin. It accepts only launcher return, window dragging and zoom. Closing the window stops the server. A parent-process watcher also shuts it down if the launcher disappears.

The [viewer](../viewer/rpf9/ui/portable.html) shows five public RPF9 header fields from a 64-byte read. It does not unpack nested assets. Text previews stop at 512 KiB. Images have a 32 MiB file limit, with an additional 64-million-pixel check for PNG previews. Media support depends on WebKit’s codecs.

**The server is reachable from this Mac.** A process on the same Mac that obtains a live session URL could request supported files in the chosen folder. Attach only the intended data directory. Keep session URLs and screenshots displaying local paths private.

## Legacy compatibility runtime

[runtime_setup.py](../runtime_setup.py) checks the selected Game Porting Toolkit 3.0 image or its inner evaluation image against the expected digest. macOS handles mounting and agreement prompts. The installer takes D3DMetal from the mounted image. It downloads pinned Wine 11 and template archives over HTTPS and verifies their expected lengths and digests. The Setup flow requests explicit SDK acceptance before fetching the Microsoft package and checking its x64 compiler DLL.

Installation needs at least 3 GiB free before staging. It initializes a 64-bit Wine profile, stops it and can copy that clean profile for Online. It preserves an existing Online profile and refuses to replace an existing runtime directory. The runtime and Online profile publish separately, so a failed run can leave one of them present. Check both locations before retrying.

At play time, the engine supplies the launch script and renderer. Wine provides the Windows environment, while D3DMetal translates graphics work for Metal. The client can check expected files and pass options. Actual rendering, shader compilation, controller behavior and game compatibility depend on the supplied components.

## Legacy Story and Online isolation

[Game.swift](../Sources/Game.swift) checks readiness again before launch. Story runs `run_with_eb_shim.sh` in the selected engine folder with the Story Wine prefix, state and logs. The safe profile requests windowed 1280 × 720, a 0.67 scale and frame generation off. This sets a frame-rate target. Use actual samples to judge performance.

[FPSPanel.swift](../Sources/FPSPanel.swift) needs a recent, valid renderer log sample before it displays a number. It prefers a live reading, then the older renderer’s window-title sample, then the rounded log value. If the last log sample is over 12 seconds old, the badge stops using it. A missing badge can therefore indicate stale telemetry even when the game window is visible.

## Joining a server

When a working legacy engine, runtime and profile are present, an upgrade keeps that Online route by default. Otherwise WinMac Story also supplies Online. Selecting WinMac under Online switches Story to the same toolkit. The two modes share the download and the game paths. Selecting an existing legacy engine in Online leaves WinMac Story enabled.

[community.py](../community.py) accepts only the two installed WinMac locations in Ethanol’s Library. It passes the selected executable as its own argument. It sets `WINMAC_MODS=0` to skip the general plugin folder and supplies only the newly verified session directory through `WINMAC_MODS_DIR`. The [WinMac loader](https://github.com/sahib453/WinMac/blob/v0.1.22/apps/winmac/src/mods.rs) delegates the adjacent ASI to ViceHook. The prewarmer runs automatically against the Online cache. Hold to Quit stops the launch process group and targets the Online Wine prefix. It does not stop Story’s Wine server.

[CommunityServers.swift](../Sources/CommunityServers.swift) fetches the VI:MP master list over HTTPS with an ephemeral session, a 1 MiB response limit and redirects disabled. Refreshing the list contacts the directory. Selecting a row does not join. [CommunityClient.swift](../Sources/CommunityClient.swift) resolves the build before asking for confirmation.

| Selection | Version passed to the session manager |
| --- | --- |
| Auto with server version `0.4.1-beta.1` or `0.4.1-beta.2` | Beta `0.4.1-beta.2` |
| Auto with any other version, including `0.3.9` | Stable `0.4.0` |
| Stable or Beta | The explicitly selected client version |

[install_online.py](../install_online.py) uses fixed release locations, archive sizes and hashes. It checks the selected members before publishing missing files individually and refuses conflicting existing files. A retry can reuse verified files from a partially completed installation. [community.py](../community.py) validates a public IPv4 endpoint, player name and session identifier, then verifies the chosen client and Mac page helpers again. The server list supplies neither executable paths nor download URLs. The client does not retry a refused join automatically with another build.

[ClientPrivacy](../Sources/Privacy.swift) limits the environment inherited by child processes to selected system values and an explicit search path. The launcher adds its own display, profile and engine settings. The native join action sends the player name and endpoint to the Python helper as a bounded JSON object on a one-use standard input pipe. Neither field is a command-line argument in that flow. The helper also accepts explicit arguments for older tools, which do not have this privacy property.

VI:MP still needs the name and endpoint in its own environment. The client and other processes running under the same Mac account can potentially access that information. The launcher creates its output files with owner-only permissions and reports generic errors in place of arbitrary engine output. This does not scrub historical or third-party logs.

Each join uses a fresh session directory. The Online helper requests a 30 FPS cap with frame generation off, sets voice, personal pages and both VI:MP log-upload options to zero in the session configuration, and uses a separate Mac window for server pages. It takes an exclusive Online session lock before launch. Online sessions share their own Wine prefix and shader cache. WinMac starts a new Online data directory for each toolkit and keeps using it between joins. The legacy route carries forward only selected settings and player preferences from earlier Online profiles. The helper does not copy Story save slots.

**These are separate storage locations within one user account.** The same external engine and Wine installation are used for both modes. A client hash match identifies expected bytes. It does not establish that a server is safe, that its pages are trustworthy or that it will accept the client. The launcher records a welcome message as **Joined**. It watches new log entries for later progress or a refusal. A welcome event alone does not establish playable access.

## Diagnostics and data handling

Paths below are relative to the current user’s home folder. `Support` means `Library/Application Support/Ethanol`.

| Location | What to check |
| --- | --- |
| `Support/Library/Runtime-3` | Wine bundle and Story `free-prefix` |
| `Support/Library/Story` | Story state, including `data/7952987A/settings.ini` |
| `Library/Logs/Ethanol/Story/ethanol_app.log` | Story launch output. Renderer logs are in the same folder. |
| `Library/Logs/Ethanol/multiplayer.log` | Online launcher output |
| `Support/VI-MP/WinMac-0.1.22` or `Support/VI-MP/WinMac-0.1.22-GPTK3` | Per-toolkit Online Wine prefix, game data and shader cache |
| `Support/VI-MP/free-prefix` and `Support/VI-MP/shader-cache` | Legacy Online profile and persistent shader cache |
| `Support/VI-MP/Sessions/<id>` | Session data, staged mods, renderer logs and `pages.log` |
| `Support/VI-MP/recent-servers.json` | Optional local join results. History defaults to off. When enabled the UI considers entries up to seven days old. |

Start with the failed step, app build, macOS version and selected mode. If needed, share only the relevant error lines. Remove local paths, player names, server addresses, session identifiers and credentials. Avoid sharing complete logs, preferences, Wine profiles or save folders.

## Reproducing checks without game files

Use a logged-in Apple silicon Mac with the Command Line Tools and Python 3.12–3.14. Run from the repository root. The Mac release bundles its own interpreter. A default source build looks for a versioned Python installation from python.org or Homebrew. The optional `ETHANOL_BUNDLE_PYTHON=1` build uses [bundle-python.sh](../bundle-python.sh) and can download a [pinned interpreter archive](python-runtime.md). The test script prefers the bundled interpreter and uses host Python for a default source build.

```bash
PYTHONPATH="$PWD/viewer" python3 -B -m unittest discover -s tests
output="$(mktemp -d)"
bash build.sh "$output"
bash check.sh "$output/Ethanol.app"
```

[check.sh](../check.sh) verifies the local ad hoc signature, checks the [package inventory](../check_package.py) for unexpected files and runs the Python tests again. The inventory compares file names. Review contents independently before publishing. Signature verification here checks bundle integrity. It cannot verify a publisher’s identity or establish notarization. The script uses a temporary home for the native checks. `--check` exercises settings, setup decisions, launch options and connection-state logic. `--files-smoke-test` creates a synthetic RPF header and nested XML file, checks filtering, search, preview and the launcher return path, then repeats the round trip. The installer tests use fixtures and simulated downloads.

These checks cover the client and the local viewer. They do not measure FPS, install the real runtime, execute a supplied engine or test a live server.
