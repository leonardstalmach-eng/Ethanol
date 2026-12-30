# Before you run Ethanol

Ethanol 2.5.1 is an **experimental Mac client**. It is an independent community project. The project claims no affiliation with or endorsement from Rockstar Games, Take-Two, Apple, Microsoft or the engine and multiplayer projects. Their names identify products and compatibility targets. Each component retains its own terms.

## Scope and trust

- The download contains the launcher, local viewer, Online integration, setup tools and a [bundled Python runtime](python-runtime.md). It contains no copy of GTA VI, game executable, game media, shader pack, engine, user profile, or VI:MP binaries. It provides no game entitlement, online account or access to official Rockstar services.
- Supply only files you are authorized to use. Check the terms for your game, platform, toolkit, engine, mods and server before use. Review agreements and approvals yourself. The viewer reads metadata and supported loose files. It does not decrypt or extract protected archives.
- The release targets Apple silicon Macs on macOS 14 or later. That is the client’s deployment target. The compatible OS range for a given engine and runtime may be narrower. No Intel Mac or Windows client is included.
- The app inside the ZIP is **ad hoc signed and unnotarized**. A matching checksum confirms the ZIP matches the published digest. Neither the digest nor ad hoc signing proves who built the app or that it is safe. If macOS refuses to open it, follow [Apple’s guidance](https://support.apple.com/en-us/102445). Keep Gatekeeper and other protections enabled. Review the source and build locally if preferred.
- WinMac for Story and experimental Online requires macOS 15+, 16 GB or more, Rosetta 2 and the Apple 4.0 beta 4 image by default. **Try GPTK 3** opts into a separate experimental profile using the Apple 3.0 image. The earlier benchmarks apply to the legacy engine.
- Linking an engine gives it the opportunity to execute scripts and native code as your user when you play. File names, version checks and folder structure cannot authenticate it. Only use trusted copies. A separate Wine profile keeps data organized, **without providing a security sandbox**.

## What connects to the internet

| Action | Destination and purpose |
|---|---|
| Browse files | The viewer uses a temporary session on `127.0.0.1` on this Mac. The browsing path needs no internet connection. |
| Copy AI prompt | Writes a checklist to the clipboard. Pasting it into a third-party assistant may share that text with its provider. Review the text and any permissions you grant. |
| Connect files in Story or Online | The checked download option fetches two [WinMac release assets](https://github.com/sahib453/WinMac/releases/tag/v0.1.22) from GitHub, about 62 MB. Uncheck it before connecting to defer network access. Installation also retrieves any missing assets. |
| Get from Apple for WinMac | Opens [Apple Developer downloads](https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit%204.0%20beta%204) for the 4.0 beta 4 image or the selected 3.0 experiment. |
| Get from Apple for the legacy engine | Opens [Apple Developer downloads](https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit%203.0). Apple handles sign-in and the toolkit download. |
| Install legacy runtime | Uses the Apple image you select. Downloads Wine and a template from Sikarugir on GitHub and an SDK package from Microsoft’s NuGet feed. The three pinned archives total about 431 MB, separate from the Apple image and Rosetta. |
| Download or verify Online | Checks local files and retrieves missing supported release files from `updates.vimp.app`. A fresh download is about 32 MB. Versions and expected hashes are pinned in the client. |
| Open or refresh Online | Requests the server list from `masterlist.vimp.app`. Listings, occupancy and reported versions are third-party data. |
| Join server | Starts a separate multiplayer client and connects to the selected community server. The server sees your network address and public name, and may supply scripts, pages or other resources. |

Service operators can receive network metadata such as your IP address. This table describes Ethanol’s own flows. The external engine, game, system components, third-party clients and server resources can have additional network behavior. Ethanol cannot enforce their privacy practices.

## Online play

Ethanol’s WinMac integration is experimental. The [VI:MP macOS guide](https://github.com/VI-MP/VI-MP/blob/main/docs/MACOS-LAUNCHER.md) describes a different engine. A working connection on one server does not establish support from the maintainers, compatibility with other servers or a sustained frame rate. Older installations with working legacy Online keep that route by default.

**Use servers you trust.** The directory is a discovery tool. Presence in it carries no guarantee of safety, uptime, moderation or compatibility. Do not enter credentials or private details into server pages or chat. Do not reuse a sensitive identifier as your public name.

Saving the name and keeping server history are optional. The launcher hides an existing saved name until you ask to see it. Public server listings can include their own addresses. The address shown in the directory is the selected server’s endpoint.

For new sessions the client writes **log_upload=0** and **log_upload_previous=0** in the VI:MP configuration. These settings request that VI:MP skip current and prior log uploads. They cannot control other components or reverse any prior uploads. The player name and endpoint are still supplied to the multiplayer client. Server operators can record information they receive.

Ethanol requests the VI:MP session with the Story add-ons and voice disabled. The multiplayer client still loads its own required modules. This does not certify compatibility with server rules or anti-cheat systems. Community servers can decline connections, require other builds, remove players or restrict access. Respect refusals and server policies. Ethanol offers no account or ban protection.

## Local data and reliability

Back up important saves, settings and engine folders before testing. Keep your older app. This build can reuse prior Ethanol folders, selected engine files and Online data. Quit other Ethanol sessions before setup. A retry preserves mismatching Online files and existing runtime directories, so a failed installation may need attention. Avoid deleting shared profiles or caches to resolve setup errors.

The browser is read-only. Viewer metadata uses folder names and relative paths. File contents, folder names, the Finder picker and the explicit engine trust confirmation can still show personal information. Review screenshots before sharing them. Story, Online, setup and the external engine can create or change settings, profiles, logs, downloads and caches. Local logs and session folders may include file paths, server addresses and player identifiers. See [storage and diagnostics](architecture.md) before sharing excerpts. Do not upload complete logs, game files, credentials, personal information or third-party binaries.

The app can crash, fail to start or lose unsaved progress. The [M5 measurements](performance.md) describe earlier test sessions. Performance varies with scene, version, settings, display mode, thermal conditions and other workloads. Generated-frame estimates have not been independently measured at the display. No minimum frame rate or stable 30 FPS is promised.

See the [GPL-3.0 warranty and liability terms](../LICENSE) and [third-party notices](../THIRD_PARTY.md).
