# How Ethanol Integrated works

**v2.4.4 preview** combines an Apple silicon Swift launcher with an in-bundle engine, a Python viewer and optional multiplayer clients. See [Setup](setup.md) for user instructions, [Build](build.md) for source builds and [Review](review.md) for permissions and network activity.

## App and setup

The executable uses AppKit and SwiftUI to manage the launcher, setup, Game Files, Online and the in-game panels. The bundle identifier is `org.ethanol.integrated.preview`. Setup reads the saved game paths and computes the next incomplete step for the selected mode.

| Path | Required inputs | Launch path |
|---|---|---|
| Files | Python and a folder with at least one readable top-level RPF | Local Python viewer and a WebKit window |
| Story | Game folder, Scarlett, built-in engine and installed Mac runtime | The bundled launch script runs the renderer through Wine |
| VI:MP | Story prerequisites plus the VI:MP profile, clients and page helper | The session helper verifies and stages the selected client, then starts the engine |
| FasterMP | Story prerequisites plus its own two verified DLLs | A separate session helper prepares its own profile and stages FasterMP |

The public directory for FasterMP can be browsed before installation. The app and default source build bundle [CPython 3.12](python-runtime.md).

The folder check examines the selection and its immediate `App` child. For play, Ethanol checks for seven nonempty [required archives](setup.md#connect-the-folder-and-scarlett), the expected executable name and an `MZ` header. These checks detect misplaced files and missing selections. They cannot authenticate the game or establish version compatibility. Preferences retain the paths under `gameFolder` and `gameFile`. Changing installations invalidates an unrelated Scarlett selection.

**Copy AI prompt** uses the setup state, known archive names and fixed instructions. It omits selected paths, logs and player information. Its only output is the clipboard.

## Engine and runtime

The engine comes from `Contents/Resources/Engine` inside the app. It includes a modified rebuild of VODKA 0.9.0 under GPL-3.0. See the [engine source and build instructions](build.md). Startup checks the launch script, graphics shim, Windows launcher, renderer, native helpers, shader replacement directory and Story menu files. This is a layout check. There is no engine picker or import from another app.

The runtime lives outside the app. Setup compares the Apple toolkit image or its inner evaluation image to the expected digest, then uses macOS to mount it. The installer checks D3DMetal 3.0 and the shared graphics library against Apple signing requirements. The MetalFX bridge comes from the verified toolkit image. It verifies pinned Wine 11, template and Microsoft SDK downloads and checks the x64 compiler DLL. SDK download requires explicit license acceptance.

Installation stages a 64-bit Wine profile and initializes the separate VI:MP profile. Existing runtime directories are protected against replacement. A partial failure can leave one profile present. Inspect both paths before retrying. FasterMP creates its own profile at first launch.

Story prepares the writable menu directory only if the optional menu is enabled. The expected plugins must match the bundled copies. Community sessions stage their own modules separately. They share the installed Wine binaries with Story and keep separate state. This separation provides no operating-system sandbox.

## Local file viewer

Game Files starts a Python process with a fresh session identifier and a temporary loopback port. The launcher checks readiness before loading the session URL in a nonpersistent WebKit view.

| Session route | Purpose |
|---|---|
| `api/info` | Readiness |
| `api/files` | Recursive inventory of visible files within the selected directory |
| `api/files/inspect` | Metadata and a format-specific preview |
| `api/files/media` | Supported loose media, with byte ranges for seeking |

The server checks the loopback host and session prefix. Inventory skips hidden entries and symlinks. Reads open path components relative to the selected directory and reject unsafe traversal. Keep the session URL private because it is reachable on the same Mac. Closing the viewer stops its server.

RPF9 inspection reads a 64-byte header. The viewer leaves archive contents packed. Text previews stop at 512 KiB, image files at 32 MiB, and playback depends on WebKit codec support.

## Live mission replay

[ReplayPicker](../Sources/ReplayPicker.swift) searches a local checkpoint catalog. [opening.py](../opening.py) creates a private run under `~/Library/Application Support/Ethanol Integrated/Prologue/Runs/`, copying the Story saves for a replay and isolating writes. Fresh prologue only seeds player preferences. The separate prefix and cache are reused. The two replay plug-ins are staged only for catalog launches.

[ReplayMonitor](../Sources/ReplayMonitor.swift) follows the run’s log from its current byte offset. A switch writes one local request with an identifier and two catalog keys. The [modified Dear Diary plug-in](../HelperSource/replay/README.md) validates the pair and queues a reload. It waits for stable gameplay with no active mission before asking the replay system to start the selection. Ethanol waits for a matching request and checkpoint confirmation. Old confirmations cannot finish the new switch. The camera observer reports sustained camera changes and the F9 command. No network service is required for the switch.

## Multiplayer routing

Both directory requests use ephemeral HTTPS sessions, a 1 MiB response limit and disabled redirects. Server listings supply metadata. Installer URLs and file hashes are fixed in the client.

### VI:MP

**Auto** selects Beta `0.4.1-beta.2` for advertised versions `0.4.1-beta.1` and `0.4.1-beta.2`. Other versions select Stable `0.4.0`. An explicit choice overrides Auto. The server may reject the selection. Ethanol does not automatically retry with another build.

The launcher sends a bounded JSON object with the endpoint and public name to the helper through standard input. The helper validates the request, checks the chosen client and page helper, and prepares a fresh session directory. VI:MP receives the endpoint and name in its environment. A per-client lock prevents overlapping sessions. Story save slots stay out of VI:MP. The helper requests a 30 FPS cap with frame generation off and writes the [session settings](review.md#online-play). A welcome event can mark a connection as joined before gameplay becomes available.

### FasterMP

The browser accepts protocol 11 listings with a valid public endpoint, matching port, plausible capacity and player count, and a 64-character hexadecimal fingerprint. It deduplicates addresses, keeps only player counts and ranks occupied servers with free slots first. Reported occupancy can change before launch.

The installer pins build **215**. It checks the archive and selected members against expected sizes and SHA-256 digests, declines redirects and preserves conflicting files. Launch rechecks `sixm.dll` and `sixm_host.dll` and stages only those two client modules. Automatic updates are disabled in this profile.

A confirmed destination travels to the session helper over standard input. The helper writes a single-launch request with the endpoint, fingerprint and mode and removes its own request on exit. A launch without an explicit destination may use the client’s prior session. The renderer requests 30 FPS with frame generation off. The companion test reached a host timeout on M5 before joining. No successful FasterMP session has been established for this build.

## Local storage

All paths below are relative to the current user’s home folder. **Support** means `Library/Application Support/Ethanol Integrated`. **Logs** means `Library/Logs/Ethanol Integrated`.

| Path | Contents |
|---|---|
| `Support/Library/Runtime-3` | Wine and Story’s `free-prefix` |
| `Support/Prologue` | Replay prefix, shader cache and separate run directories containing local saves, replay logs and checkpoint images |
| `Logs/Prologue` | Opening and replay launcher and renderer logs |
| `Support/Library/Story` | Story state, settings and optional menu files |
| `Support/VI-MP` | VI:MP clients, `free-prefix`, shader cache and optional `recent-servers.json` |
| `Support/VI-MP/Sessions/<id>` | Per-launch VI:MP data, modules and diagnostics |
| `Support/FasterMP` | FasterMP client, `free-prefix`, data and shader cache |
| `Support/FasterMP/Sessions/<id>` | Session modules and host log under `mods` |
| `Logs/Story/ethanol_app.log` | Story launch output |
| `Logs/multiplayer.log` and `Logs/faster.log` | VI:MP and FasterMP launch output |

The launcher filters inherited environment variables for child processes. It opens its launch logs with owner-only permissions and reports short errors instead of copying arbitrary third-party output into the interface. Local logs and client profiles can still contain identifying details. [Redact diagnostics](review.md#local-data) before sharing.

## Story Quick Resume

The launcher requests a pause using a unique ticket. It waits for the game window to disappear and for the renderer to finish the graphics, compute and copy queues at a frame boundary. It checks the ticket, response age and game process again before suspending it. A missing or late response cancels the pause. The launcher signals the wake before continuing the same process. [GPU wait handling and checks](../EngineFix/README.md) explain how the renderer accounts for the time spent suspended.

## Interpreting performance

The FPS panel uses a live sample when available, then a renderer title sample or recent log reading. Stale data can cause the badge to disappear. Generated display frames and end-to-end input latency require separate measurements. The [M5 benchmark report](performance.md) covers earlier builds. The [2.4.3 Story test](performance.md#story-quick-resume) measures window visibility and focus separately from ongoing rendering.
