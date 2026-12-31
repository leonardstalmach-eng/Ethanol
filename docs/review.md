# Before you open Ethanol Integrated

**v2.4.4 is an experimental Apple silicon Mac preview.** The app targets macOS 14 or later. A compatible runtime and game are required for play. No Intel Mac or Windows build is included.

## What you are installing

The [release ZIP](https://github.com/leonardstalmach-eng/Ethanol/releases/tag/v2.4.4) contains one app with the native launcher, file viewer, [Python runtime](python-runtime.md), setup and multiplayer helpers, and a modified rebuild of VODKA 0.9.0. The game, Scarlett executable, saves, player profiles, Apple toolkit, Wine installation and multiplayer clients are separate. The package grants no game entitlement, account or access to official Rockstar services.

- **Check the download.** Compare it with the release checksum as described in [Setup](setup.md#install-the-app). The app is ad hoc signed and unnotarized. A matching digest confirms the file matches the published digest. An ad hoc signature checks bundle integrity. Neither establishes the publisher’s identity or guarantees safety.
- **If macOS blocks launch**, follow the [first-open checklist](setup.md#if-macos-says-ethanol-integrated-not-opened), keep system protections enabled. Review the system message and [Apple’s guidance](https://support.apple.com/en-us/102445). You can inspect the code and [build from source](build.md).
- **Use trusted inputs.** Only use game files and services you have permission to use. Check the terms for your game, platform, toolkit, mods and server. Handle sign-in, licenses and approvals yourself.
- **Back up saves first.** A crash or interrupted setup can cause lost progress. Separate Wine profiles keep state apart, but code still runs under your Mac account. Treat clients, server content and game executables as software with access to that account.

## Network activity

| Action | What happens |
|---|---|
| Browse Game Files | The app loads a temporary viewer on `127.0.0.1` on your Mac. Local browsing works offline. |
| Copy AI prompt | Writes a checklist to the clipboard. Review it before pasting into an external assistant. That assistant may receive the pasted text and any access you grant. |
| Get from Apple | Opens [Apple Developer downloads](https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit%203.0). Apple handles sign-in and the toolkit download. |
| Install Mac runtime | Reads your selected Apple image. Fetches Wine and its template from Sikarugir on GitHub and an SDK package from Microsoft’s NuGet feed after license acceptance. These downloads total about 431 MB, separate from the Apple image and Rosetta. |
| Set up VI:MP | Downloads or verifies pinned files from `updates.vimp.app`. A fresh download is about 32 MB. |
| Open or refresh VI:MP listings | Requests the directory from `masterlist.vimp.app` when VI:MP setup is complete. |
| Browse FasterMP | Requests public listings from `fastermp.app/api/servers`. Download and Verify can fetch a separate archive of about 21 MB from `fastermp.app`. |
| Start a multiplayer client | The client can contact its services and the selected server. FasterMP may reconnect to its previous server if launched without a selection. |

Remote services can receive your IP address and other connection metadata. The table covers Ethanol’s own flows. The game, runtime, operating system, clients and server resources may have additional network behavior.

## Online play

**Join only servers you trust.** A listing, player count or matching client checksum says little about a server’s safety. Servers can receive your IP address and player name, record activity and supply pages, scripts or other resources. FasterMP can also expose your public identity key and run downloaded server scripts. Keep sensitive information out of chat and server pages.

**VI:MP** asks for a public name before joining. Saving that name and recording recent server results are optional. The saved name is hidden in the join window until revealed. Turning history off hides existing entries and stops new entries. The helper requests `voice=0`, `personal_pages=0`, `log_upload=0` and `log_upload_previous=0`. These settings cover VI:MP’s own features. They cannot retract previous uploads or control what other components send. The multiplayer process still receives the name and endpoint.

**FasterMP** uses a separate client and profile. The launcher requests that FasterMP disable analytics with `FASTERMP_NO_ANALYTICS=1`. VI:MP’s privacy switches do not configure FasterMP. The user must confirm launch or joining. In the companion M5 test the host timed out before it joined. A visible directory or startup window does not prove a connection.

Ethanol excludes the Story menu from both multiplayer paths. Each client still loads its required modules. Servers may require a particular version, additional content or an approved graphics driver, and may refuse connections. Respect server rules and refusals. Ethanol offers no account or ban protection.

## Local data

Missions copies saves into a local replay directory and runs two offline plug-ins. These runs, their logs and the replay cache can persist and use disk space. Treat them as private. Keep backups. Switching replaces your current replay. Scene detection can miss cues and a game or mod crash can end a replay. See [how it works](architecture.md#live-mission-replay). The optional FasterMP player selection sends a single timed controller press for the selected free-roam launch. Leave it off to make the selection yourself.

Only attach a dedicated game folder. The read-only viewer lists visible files and permits previews of supported formats. Another process on the same Mac with a live viewer URL could request supported files from that folder. Keep viewer URLs private. Archive inspection reads header data and leaves protected contents packed.

Paths, preferences, optional server history, client identity data, profiles, logs, saves and caches can persist after the app closes. [Local storage locations](architecture.md#local-storage) describe where to look. Keep previous apps and backups. Never share Wine profiles, complete logs, session folders, game files, keys, credentials or dumps. For bug reports, provide a short redacted error, version, mode and step. Check screenshots for names, home folders, server addresses and session identifiers.

## Stability and attribution

A companion build with the 2.4.3 renderer and suspension code completed [five Story resumes](performance.md#story-quick-resume) in a single city session. Quick Resume keeps the game in RAM and loses the session on exit. Save before quitting. Longer suspensions, sleep, active missions and multiplayer joins were outside this test. Earlier M5 frame rates and estimated generated frames cannot predict your performance.

Ethanol is independent of Rockstar Games, Take-Two, Apple, Microsoft and the underlying engine and multiplayer projects. Product names identify compatibility targets. No affiliation or endorsement is claimed. See the [GPL-3.0 license and warranty terms](../LICENSE) and [third-party notices](../THIRD_PARTY.md).
