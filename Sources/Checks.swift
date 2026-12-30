import AppKit

/// `Ethanol --check`: tries the presets and the settings in a temporary folder, and the in-game menu's pages, without a window and without the game.
/// Prints one line per check and ends with 1 if any failed. Nothing of the user's is read or changed.
enum Checks {
    private static var failed = 0
    private static func check(_ ok: Bool, _ what: String) { print(ok ? "ok    \(what)" : "FAIL  \(what)"); if !ok { failed += 1 } }

    static func run() -> Int32 {
        let fm = FileManager.default, dir = fm.temporaryDirectory.appendingPathComponent("ethanol-check-\(getpid())"), suite = "io.github.ethanol.check.\(getpid())"
        setenv("GTA6_M5_STATE", dir.path, 1)  // before Places reads it
        guard Places.state.path == dir.path, let d = UserDefaults(suiteName: suite) else { print("FAIL  no folder of its own to check in"); return 1 }
        d.removePersistentDomain(forName: suite)
        defer { d.removePersistentDomain(forName: suite); try? fm.removeItem(at: dir) }
        let ini = "; a comment\r\ncrowd_density = 50%\r\nother = 7\r\ntraffic_density = 100%\r\n"
        try? fm.createDirectory(at: Places.settings.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? ini.write(to: Places.settings, atomically: true, encoding: .utf8)

        let s = PresetStore(), c = Choices(store: s, defaults: d)
        check(c.showFPS, "Ethanol FPS is on by default")
        let beforeFPS = c.options
        c.showFPS = false
        check(!Choices(store: s, defaults: d).showFPS && c.options == beforeFPS, "FPS switch persists independently from game options")
        c.showFPS = true
        let now = Date(), recent = Reading(time: now, fps: 24.7, draws: 6200)
        let windowRate = UInt64(10000 << 10) | 23
        check(RendererRate.decode(windowRate, uptime: 10.1) == 23 &&
              FPSMeter.value(title: "Ethanol", sample: recent, now: now, live: 23) == 23 &&
              FPSMeter.value(title: "Ethanol", sample: recent, now: now) == 25,
              "fixed Ethanol title keeps the live counter and falls back to the renderer log")
        check(RendererRate.decode(windowRate, uptime: 14) == nil &&
              RendererRate.decode(windowRate, uptime: 9) == nil &&
              RendererRate.decode(0, uptime: 1) == nil &&
              RendererRate.decode(windowRate | 1023, uptime: 10.1) == nil,
              "stale, invalid and uninitialized short samples are ignored")
        let gameTitle = "Americas | VODKA 23 fps 43.5 ms/frame 6378 draws/frame"
        check(FPSMeter.value(title: gameTitle, sample: recent, now: now) == 23 &&
              FPSMeter.value(title: nil, sample: recent, now: now) == 25, "short window sample or measured log fallback")
        check(FPSMeter.value(title: gameTitle, sample: recent, now: now.addingTimeInterval(13)) == nil &&
              FPSMeter.value(title: gameTitle, sample: nil, now: now) == nil &&
              FPSMeter.rate("Browser | VODKA 30 fps") == nil, "missing or stale readings do not show as live")
        let display = CGRect(x: -1600, y: -130, width: 1600, height: 900)
        let window = CGRect(x: -1500, y: 0, width: 960, height: 540)
        check(FPSMeter.frame(in: window, on: display, safeTop: 0).map { window.contains($0) && $0.maxY < window.maxY - 28 } == true &&
              FPSMeter.frame(in: display, on: display, safeTop: 38).map { $0.maxY < display.maxY - 38 } == true &&
              FPSMeter.frame(in: .zero, on: display, safeTop: 0) == nil, "counter stays inside a window or below the notch on a second display")
        let joinID = UUID().uuidString
        let liveLog = dir.appendingPathComponent("Ethanol/VI-MP/Sessions/\(joinID)/logs/vodka_20261230.log")
        check(OnlinePresentation.matches(liveLog, session: joinID) &&
              !OnlinePresentation.matches(liveLog, session: UUID().uuidString) &&
              !OnlinePresentation.matches(dir.appendingPathComponent("vodka_20261230.log"), session: joinID) &&
              !OnlinePresentation.matches(liveLog.deletingLastPathComponent().appendingPathComponent("run_0.log"), session: joinID),
              "Online matches the current game window only by its own session log")
        check(OnlinePresentation.matchesStory(dir.appendingPathComponent("vodka_20261230.log"), folder: dir) &&
              !OnlinePresentation.matchesStory(liveLog, folder: dir) &&
              !OnlinePresentation.matchesStory(dir.appendingPathComponent("ethanol_app.log"), folder: dir),
              "Story gives focus only to the renderer that owns the current story log")
        let parent = ["HOME": dir.path, "USER": "Sample", "TMPDIR": dir.path,
                      "PATH": "/untrusted", "EXAMPLE_PRIVATE_VALUE": "do-not-inherit",
                      "HTTPS_PROXY": "sensitive", "BASH_ENV": "shell-init", "VIMP_NAME": "old-alias"]
        let clean = ClientPrivacy.childEnvironment(parent)
        check(Set(clean.keys) == Set(["HOME", "USER", "TMPDIR", "PATH"]) && clean["PATH"] != parent["PATH"],
              "child processes inherit only selected system settings")
        let log = dir.appendingPathComponent("private-output.log")
        let file = ClientPrivacy.openLog(log)
        try? file?.close()
        let perm = try? fm.attributesOfItem(atPath: log.path)[.posixPermissions] as? NSNumber
        check(file != nil && perm?.intValue == 0o600, "launcher output is readable only by the owner")
        let link = dir.appendingPathComponent("log-link")
        try? fm.createSymbolicLink(at: link, withDestinationURL: log)
        check(ClientPrivacy.openLog(link) == nil, "the launcher will not write a linked log")
        let sensitiveOutput = "[Ethanol] ERROR: " + dir.path + " example-user"
        let report = ClientPrivacy.launchError(sensitiveOutput, code: 1, multiplayer: true)
        check(!report.contains(dir.path) && !report.contains("example-user"), "external errors stay out of the visible status")
        check(!CommunityResult.enabled(in: d), "server history is opt-in")
        d.set(true, forKey: CommunityResult.historyKey)
        check(CommunityResult.enabled(in: d), "server history can be enabled explicitly")
        OnlineName.save("Alias_27", remember: false, in: d)
        check(d.string(forKey: OnlineName.key) == nil, "join names are not stored by default")
        OnlineName.save("Alias_27", remember: true, in: d)
        check(d.string(forKey: OnlineName.key) == "Alias_27", "remembering a name requires opting in")
        OnlineName.save("Alias_27", remember: false, in: d)
        check(d.string(forKey: OnlineName.key) == nil, "unchecking remember forgets the prior name")
        let address = "8.8.8.8:7788", alias = "-Example_21"
        if let join = OnlineLaunch(layer: dir, address: address, player: alias, session: UUID().uuidString,
                                  client: .stable, display: ["--scale", "0.67"]) {
            let arguments = join.arguments.joined(separator: " ")
            check(!arguments.contains(alias) && !arguments.contains(address) && arguments.contains("--join-stdin"),
                  "a join keeps the player name and endpoint out of the command line")
            do {
                let read = Process(), response = Pipe()
                read.executableURL = URL(fileURLWithPath: "/bin/cat")
                read.environment = clean
                read.standardInput = try join.input()
                read.standardOutput = response
                try read.run()
                let bytes = response.fileHandleForReading.readDataToEndOfFile()
                read.waitUntilExit()
                let packet = try JSONDecoder().decode([String:String].self, from: bytes)
                check(read.terminationStatus == 0 && packet == ["name": alias, "address": address],
                      "the isolated join pipe sends only the expected two fields and closes")
            } catch { check(false, "join packet could not be read") }
        } else { check(false, "synthetic join request") }
        d.set("  Pilot_14  ", forKey: OnlineName.key)
        check(OnlineName.suggested(in: d) == "Pilot_14", "Online remembers a valid player name and trims spaces")
        d.set("Invalid/name", forKey: OnlineName.key)
        check(OnlineName.suggested(in: d).hasPrefix("Player") && OnlineName.validated("A") == nil &&
              OnlineName.validated(String(repeating: "a", count: 21)) == nil, "invalid saved names are never sent")
        check(s.builtIn.count >= 2 && s.builtIn.contains(where: \.isSafe), "presets.json is found and has a safe preset (\(s.builtIn.count) in all)")
        check(Set(s.builtIn.map(\.id)).count == s.builtIn.count && Set(s.builtIn.map(\.name)).count == s.builtIn.count, "ids and names are used once")
        check(Set(s.builtIn.filter { !$0.isSafe }.map(\.picks.key)).count == s.builtIn.filter { !$0.isSafe }.count, "no two presets set the same")
        check(s.builtIn.allSatisfy { $0.speed != nil }, "every built-in preset has measured speeds")
        check(c.traffic == "default" && c.crowd == "50%", "densities are read, 100% counts as default")

        for p in s.builtIn {
            c.apply(p)
            let o = c.options, q = p.picks.tidy
            let right = p.isSafe ? o == ["--safe-profile"] : o.contains(q.size) && o.contains("--metalfx") == (q.upscaler == "metalfx") && o.contains("--fg") == q.frameGen
                && (q.upscaler == "off" ? o.contains("--no-fsr") : o.contains(q.scale)) && SettingsFile.read("crowd_density") == q.people && SettingsFile.read("traffic_density") == q.traffic
            check(c.preset?.id == p.id && right, "\(p.name) sets what it says")
        }
        let text = (try? String(contentsOf: Places.settings, encoding: .utf8)) ?? ""
        check(text.hasPrefix("; a comment\r\n") && text.contains("other = 7\r\n") && text.components(separatedBy: "\r\n").count == 5, "the rest of the settings file stays as it was")

        check(s.builtIn.first { $0.id == "sprint" }?.picks.key == "1280x720 metalfx 0.67 1x 10% 10%" &&
              s.builtIn.first { $0.id == "boost" }?.picks.key == "1920x1080 metalfx 0.50 1x 25% 25%", "both Mac profiles match the benchmark settings")
        guard let one = s.builtIn.first(where: { $0.id == "steady" }), let safe = s.builtIn.first(where: \.isSafe) else { return 1 }
        c.apply(one)
        check(c.menu == .ethanol && c.options.contains("--menu"), "single-player defaults to the Ethanol menu")
        c.menu = .funny
        check(c.options.contains("--mods") && !c.options.contains("--online-vimp"), "custom mods stay in single-player")
        c.borderless = false
        let noSpawn = "[19:00] freeroam: server example (1/32 players), no spawn point"
        let joined = noSpawn + "\n[19:00] welcome: we are player 2\n[19:01] nui: the page window is ready"
        check(CommunityClient.connection(noSpawn) == "Waiting for VI:MP" &&
              CommunityClient.connection(joined) == "Joined · No freeroam spawn" &&
              CommunityClient.connection(joined + "\n[19:02] freeroam: at the spawn point (try 1)") == "In game",
              "server menus and missing spawns stay distinct from confirmed gameplay")
        let betaRefusal = "[19:00] welcome: we are player 2\n[19:01] refused: This server checks the game's program files and does not take: d3d12_eb_shim.dll"
        check(CommunityClient.connection(betaRefusal) == "Server blocks the Mac graphics driver" &&
              CommunityClient.connection("[19:00] refused: Files not allowed on this server: d3d12_eb_shim.dll") ==
              CommunityClient.connection(betaRefusal), "Online recognizes Stable and Beta graphics refusals after welcome")
        let fixture = dir.appendingPathComponent("App")
        try? fm.createDirectory(at: fixture, withIntermediateDirectories: true)
        let gameExe = fixture.appendingPathComponent(Portable.exeName)
        try? Data("MZ".utf8).write(to: gameExe)
        try? Data("RPF9".utf8).write(to: fixture.appendingPathComponent("data.rpf"))
        check(Portable.executable(gameExe) && !Portable.executable(fixture.appendingPathComponent("data.rpf")) &&
              Portable.resolve(dir)?.path == fixture.path && !Portable.missing(fixture).isEmpty,
              "Portable setup recognizes the App folder and allows partial browsing only")
        check(Portable.engineProblem(fixture) != nil, "game folder alone cannot act as an engine")
        gameSelection(dir, fixture, gameExe, d)
        for file in Portable.engineFiles + ["ethanol/runtime/shader-replace/fixture"] {
            let item = dir.appendingPathComponent("Test Engine").appendingPathComponent(file)
            try? fm.createDirectory(at: item.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? Data("placeholder".utf8).write(to: item)
        }
        check(Portable.engineProblem(dir.appendingPathComponent("Test Engine")) == nil, "portable engine layout accepted")
        var setup = SetupState()
        check(SetupMode.allCases.allSatisfy { setup.next($0) == .python }, "Python fallback is shown only when needed")
        setup.python = true
        check(setup.steps(.files) == [.folder] && setup.next(.files) == .folder, "Files needs only a folder")
        setup.folder = true
        check(setup.next(.files) == .finish && setup.next(.story) == .folder, "partial archives are enough to browse")
        setup.complete = true
        check(setup.next(.story) == .exe, "Scarlett requested when missing")
        setup.exe = true
        check(setup.next(.story) == .engine, "found Scarlett skips a step")
        setup.engine = true
        check(setup.next(.online) == .runtime, "engine alone does not satisfy runtime")
        setup.runtime = true
        check(setup.next(.story) == .finish && setup.next(.online) == .runtime, "Story remains usable without the Online profile")
        setup.profile = true
        check(setup.next(.online) == .clients, "Online client install follows the separate profile")
        setup.clients = true
        check(SetupMode.allCases.allSatisfy { setup.next($0) == .finish }, "complete setup offers an explicit finish action")
        let engineFixture = dir.appendingPathComponent("Test Engine")
        check(EngineImport.resolve(engineFixture)?.path == engineFixture.path && EngineImport.resolve(fixture) == nil,
              "only the portable layout is accepted as an engine")
        for version in [9, 12] {
            try? fm.copyItem(at: engineFixture, to: dir.appendingPathComponent("Engine-" + String(version)))
        }
        check(EngineImport.suggested(in: dir)?.lastPathComponent == "Engine-12", "suggest the newest complete prior engine")
        var metalSetup = SetupState(python: true, folder: true, complete: true, exe: true, autoEngine: true)
        check(metalSetup.next(.story) == .engine && !metalSetup.steps(.story).contains(.runtime) &&
              metalSetup.next(.online) == .engine && metalSetup.steps(.online) == [.folder, .exe, .engine, .clients],
              "both WinMac modes include their own runtime and Online adds VI:MP")
        metalSetup.metal = true
        check(metalSetup.next(.story) == .finish && metalSetup.next(.online) == .clients,
              "WinMac Online still requires the separate clients")
        metalSetup.clients = true
        check(metalSetup.next(.online) == .finish && metalSetup.steps(.files) == [.folder],
              "managed Online does not depend on legacy runtime or prefix files")
        metalSetup.engine = true
        metalSetup.metal = false
        check(metalSetup.next(.online) == .engine && metalSetup.next(.story) == .engine,
              "a legacy engine cannot satisfy a pending WinMac toolkit switch")
        check(Portable.usesMetalOnline(story: true, legacy: false, preference: nil) &&
              !Portable.usesMetalOnline(story: true, legacy: true, preference: nil) &&
              Portable.usesMetalOnline(story: true, legacy: true, preference: true) &&
              !Portable.usesMetalOnline(story: true, legacy: true, preference: false) &&
              !Portable.usesMetalOnline(story: false, legacy: true, preference: true),
              "upgrades keep configured legacy Online until an explicit WinMac switch")
        let managedPrompt = SetupPrompt.standalone(folder: nil, engine: false, autoEngine: true)
        check(managedPrompt.contains("WinMac") && managedPrompt.contains("4.0 beta 4") &&
              !managedPrompt.contains("Microsoft") && !managedPrompt.contains("3.0") && !managedPrompt.contains(dir.path),
              "managed Story prompt avoids legacy toolkit and paths")
        let experimental = SetupPrompt.standalone(folder: nil, engine: false, autoEngine: true, toolkit3: true)
        check(experimental.contains("3.0 (experimental") && !experimental.contains("4.0 beta") &&
              MetalStory.location(toolkit3: true) != MetalStory.location(toolkit3: false),
              "toolkit 3 and 4 have independent Story profiles and setup prompts")
        let onlinePrompt = SetupPrompt.standalone(folder: fixture, game: gameExe, wantsOnline: true,
                                                   engine: false, autoEngine: true)
        check(onlinePrompt.contains("WinMac Online is experimental") && onlinePrompt.contains("4.0 beta 4") &&
              onlinePrompt.contains("Bink2Scarlett.dll") && onlinePrompt.contains("Download for the Online clients") &&
              onlinePrompt.contains("Open Online") && !onlinePrompt.contains("Open launcher") && !onlinePrompt.contains("Microsoft"),
              "managed Online prompt covers title libraries, selected toolkit and client download")
        let online3 = SetupPrompt.standalone(folder: nil, image: true, wantsOnline: true, engine: false,
                                             autoEngine: true, toolkit3: true)
        check(online3.contains("selected Game Porting Toolkit 3.0") && !online3.contains("Get from Apple") &&
              !online3.contains("4.0 beta") && online3.contains("Open Online"),
              "Online respects the experimental GPTK 3 selection and detected image")
        let onlineProfiles = [true, false].map { MetalStory.profile(root: MetalStory.location(toolkit3: $0), online: true) }
        check(onlineProfiles[0] != onlineProfiles[1] && onlineProfiles.allSatisfy {
            $0.deletingLastPathComponent().deletingLastPathComponent().path == Portable.mp.path &&
            $0.lastPathComponent == "prefix" && !$0.path.contains("wineprefix-play")
        }, "WinMac Online uses a distinct Wine prefix for each toolkit, outside Story")
        let split = dir.appendingPathComponent("My file & other/game_scarlett_master.exe")
        let env = MetalStory.environment(root: dir, folder: fixture, executable: split,
                                        options: ["--res", "1920x1080", "--scale", "0.58", "--menu"], showFPS: false)
        check(env["WINMAC_PREWARM"] == "0" && env["WINMAC_GAME_DIR"]?.hasSuffix("\\App") == true &&
              MetalStory.arguments(root: dir, executable: split).last == split.path,
              "WinMac uses both selected paths as data when Scarlett is separate")
        check(env["WINMAC_CROWD_DENSITY"] == "1" && env["WINMAC_TRAFFIC_DENSITY"] == "1" &&
              env["WINMAC_DRAW_SCALE"] == "1" && env["WINMAC_KEYS"] == "" && env["WINMAC_MODS"] == "0",
              "WinMac preserves street population and manual input")
        check(env["WINMAC_OUTPUT"] == "1920x1080" && env["WINMAC_UPSCALER_MODE"] == "balanced" &&
              env["WINMAC_METALFX_FG"] == "0" && env["WINMAC_METAL_FPS_OVERLAY"] == "0",
              "WinMac respects the picture and HUD settings")
        let same = MetalStory.environment(root: dir, folder: fixture, executable: gameExe, options: ["--safe-profile"], showFPS: true)
        check(same["WINMAC_PREWARM"] == nil && same["WINMAC_OUTPUT"] == "1280x720" &&
              same["WINMAC_SAVES_FOLDER"] == "0" && same["WINEPREFIX"] == dir.appendingPathComponent("target/wineprefix-play").path,
              "WinMac uses an isolated profile, automatic shader preparation and 720p safe mode")
        check(!MetalStory.complete(at: fixture), "the game alone cannot satisfy WinMac setup")
        let subfolder = dir.appendingPathComponent("Separate Scarlett")
        try? fm.createDirectory(at: subfolder, withIntermediateDirectories: false)
        let secondExe = subfolder.appendingPathComponent(Portable.exeName)
        try? Data("MZsecond".utf8).write(to: secondExe)
        check(StoryInputs.missing(in: fixture).count == 3, "missing title libraries are detected before download")
        for library in StoryInputs.libraries { try? Data("fixture".utf8).write(to: fixture.appendingPathComponent(library)) }
        check(StoryInputs.missing(in: fixture).isEmpty, "title libraries are taken from the game folder")
        var input: StoryInputs? = try? StoryInputs(folder: fixture, file: secondExe, parent: dir)
        if let file = input?.executable {
            let parent = file.deletingLastPathComponent()
            check(file.resolvingSymlinksInPath() == secondExe.resolvingSymlinksInPath() &&
                  StoryInputs.libraries.allSatisfy {
                      let target = parent.appendingPathComponent($0).resolvingSymlinksInPath()
                      return target.path == fixture.appendingPathComponent($0).resolvingSymlinksInPath().path && Portable.nonempty(target)
                  } && parent.path != fixture.path,
                  "split Scarlett input gets a private view with game libraries")
            input = nil
            check(!fm.fileExists(atPath: parent.path) && Portable.executable(secondExe) && Portable.executable(gameExe) &&
                  StoryInputs.missing(in: fixture).isEmpty, "cleaning up split inputs preserves original files")
        } else { check(false, "split game layout could not be prepared") }
        let adjacent = try? StoryInputs(folder: fixture, file: gameExe, parent: dir)
        check(adjacent?.executable == gameExe, "a complete install launches directly")
        let metalLog = dir.appendingPathComponent("metal-frame.log")
        let sample = "\u{1B}[2m2026-12-30T19:00:11.120000Z\u{1B}[0m INFO winmac_gpu::metal: metal frame summary frame=50 \u{1B}[3mfps\u{1B}[0m=29.40 frame_ms=34.0\n"
        try? Data(sample.utf8).write(to: metalLog)
        let readings = LogTail(metalLog).more()
        check(readings.count == 1 && readings.first?.fps == 29.4 && readings.first?.completeCityWindow == false,
              "WinMac console color and summary lines produce a reading without a gameplay claim")
        let fresh = SetupPrompt.standalone(folder: nil, engine: false)
        check(fresh.contains("→ Story") && fresh.contains("Choose folder") && fresh.contains(Portable.exeName) &&
              fresh.contains("Use existing") && fresh.contains("Choose engine") && fresh.contains("older Ethanol.app") &&
              fresh.contains("Get from Apple") && fresh.contains("Choose DMG") && fresh.contains("Microsoft Windows SDK") &&
              fresh.contains("Open launcher") && !fresh.contains("Online") && !fresh.contains("Python"),
              "fresh Story prompt covers the folder, trusted engine and runtime without optional downloads")
        let emptyFiles = SetupPrompt.standalone(folder: dir.appendingPathComponent("private-drive"),
                                                python: false, filesOnly: true)
        check(emptyFiles.contains("→ Files") && emptyFiles.contains("Reconnect") && emptyFiles.contains("Choose folder") &&
              emptyFiles.contains("Python 3.12") && !emptyFiles.contains("private-drive"),
              "Files prompt covers a disconnected drive and missing Python without naming the drive")
        let files = SetupPrompt.standalone(folder: fixture, wantsOnline: true, engine: false, filesOnly: true)
        check(files.contains("Browse files") && !files.contains("Choose folder") &&
              ["Online", "Scarlett", "engine", "Install", ".rpf", "Download"].allSatisfy { !files.contains($0) },
              "Files mode needs only one archive and skips all play requirements")
        let partial = SetupPrompt.standalone(folder: fixture, game: gameExe, image: true, wantsOnline: true)
        check(partial.contains("→ Online") && partial.contains("shaders.rpf") && !partial.contains("data.rpf") &&
              !partial.contains(Portable.exeName) && !partial.contains("Get from Apple") && !partial.contains("Choose DMG") &&
              partial.contains("selected Game Porting Toolkit") && partial.contains("Download") && partial.contains("Open Online"),
              "Online prompt names only missing archives and reuses an existing executable and disk image")
        for file in Portable.missing(fixture) { try? Data("RPF9".utf8).write(to: fixture.appendingPathComponent(file)) }
        let winMacReady = SetupPrompt.standalone(folder: fixture, game: gameExe, runtime: true, clients: true,
                                                 wantsOnline: true, autoEngine: true)
        check(winMacReady.contains("Open Online") && winMacReady.contains("experimental") &&
              ["Install", "Download", "profile is missing", "Open launcher"].allSatisfy { !winMacReady.contains($0) },
              "a complete WinMac Online install skips legacy profile recovery and downloads")
        let ready = SetupPrompt.standalone(folder: fixture, game: gameExe, runtime: true,
                                           clients: true, profile: true, wantsOnline: true)
        check(ready.contains("server list") && ready.contains("Auto") && ready.contains("Open Online") &&
              ["Install", "Download", "Choose engine", ".rpf", "Open launcher"].allSatisfy { !ready.contains($0) },
              "ready Online prompt finishes at the server list without installing anything")
        let storyReady = SetupPrompt.standalone(folder: fixture, game: gameExe, runtime: true)
        check(storyReady.contains("Open launcher") && storyReady.contains("Play is available") &&
              ["Online", "Download", "Install", ".rpf", "engine", "Scarlett"].allSatisfy { !storyReady.contains($0) },
              "ready Story prompt stops at Play and skips completed steps")
        let noProfile = SetupPrompt.standalone(folder: fixture, game: gameExe, runtime: true, wantsOnline: true)
        check(noProfile.contains("Online profile is missing") && noProfile.contains("without resetting Story") &&
              !noProfile.contains("Open Online") && !noProfile.contains("Download"),
              "a missing Online profile stops setup without disturbing Story")
        let local = SetupPrompt.local(engineFound: false)
        check(local.contains("engine folder") && local.contains("immediately launches") &&
              !SetupPrompt.local(engineFound: true).contains("Choose Folder"), "local prompt handles the separate engine picker")
        let prompts = [fresh, emptyFiles, files, partial, ready, storyReady, noProfile, local,
                       managedPrompt, experimental, onlinePrompt, online3, winMacReady]
        check(prompts.allSatisfy { text in
            text.contains("Never launch the game or join a server") && text.contains("approvals to me") &&
            !text.contains(dir.lastPathComponent) && !text.contains(fixture.path) && !text.contains(gameExe.path)
        }, "every prompt protects approvals, omits personal paths and stops before starting a game")
        let clipboard = NSPasteboard.withUniqueName()
        check(SetupPrompt.copy(fresh, to: clipboard) && clipboard.string(forType: .string) == fresh &&
              SetupPrompt.copy(ready, to: clipboard) && clipboard.string(forType: .string) == ready,
              "Copy AI prompt replaces the previous text on an isolated clipboard")
        clipboard.releaseGlobally()
        let standaloneSafe = Portable.storyOptions(["--safe-profile"])
        check(standaloneSafe.contains("--ethanol") && !standaloneSafe.contains("--mods") && !standaloneSafe.contains("--menu") &&
              !standaloneSafe.contains("--safe-profile"), "Portable fallback does not require the old renderer or mods")
        let online = c.onlineDisplayOptions
        c.borderless = true
        check(!online.contains("--borderless") && !online.contains("--mods") && !online.contains("--menu") &&
              !online.contains("--fg") && c.onlineDisplayOptions == online + ["--borderless"],
              "Full changes only Online presentation and never loads single-player mods")
        c.menu = .off
        check(c.preset?.id == one.id, "Picture and Menu are not part of a preset")
        c.size = 1; c.scale = 3; c.metalFX = false; c.setCrowd("10%")
        let mine = c.picks
        check(c.preset == nil && mine.size == "1600x900" && mine.upscaler == "fsr" && mine.people == "10%", "a changed card makes it custom")
        c.apply(safe)
        check(c.own == mine && c.picks == mine && c.options == ["--safe-profile"], "safe keeps the own picks")
        c.apply(one)
        check(s.custom == mine && c.preset?.id == one.id && !c.safe, "leaving safe for another preset keeps them too")
        c.set(mine)
        check(c.picks == mine && c.preset == nil, "and they come back")
        c.apply(one); c.setCrowd("0%")
        let second = c.picks
        c.apply(safe); c.set(second)
        check(s.custom == mine && c.picks == second, "own picks from before are still there after safe")
        c.set(mine)
        check(s.custom == second && c.picks == mine, "going back to them swaps the two")
        c.scale = 0
        check(!c.picks.frameGen && c.picks.upscaler == "off" && c.options.contains("--no-fsr"), "no upscaler, no frame generation")
        c.set(mine)

        check(!s.save(one.name, mine) && !s.save("custom", mine) && !s.save("  ", mine) && s.mine.isEmpty, "names of built-in presets and empty ones are refused")
        check(s.save("night ride!", mine) && s.mine.first?.name == "NIGHT R", "a name is cut to what the card can show")
        check(c.preset?.name == "NIGHT R" && PresetStore().mine == s.mine, "the own preset is chosen and still there after a restart")
        var other = mine; other.frameGen = true
        check(s.save("NIGHT R", other) && s.mine.count == 1 && s.mine[0].picks == other, "saving under its name changes it")
        s.ran(other.key, fps: 28.94, minutes: 12)
        check(PresetStore().run(other.key) == .init(fps: 28.9, minutes: 12) && s.run(mine.key) == nil, "a run is remembered for exactly these settings")
        s.delete(s.mine[0])
        check(PresetStore().mine.isEmpty, "a deleted preset stays deleted")
        try? "{}".write(to: PresetStore.ownFile, atomically: true, encoding: .utf8)
        check(PresetStore().custom == nil && fm.fileExists(atPath: PresetStore.ownFile.path), "a file with parts missing is still read")
        // Today's format, word for word. If this fails, a change to Picks or Preset would throw away what the user saved.
        try? #"{"presets":[{"id":"own-LEO","name":"LEO","picks":{"size":"1920x1080","upscaler":"fsr","scale":"0.50","frameGen":true,"people":"10%","traffic":"25%"}}],"custom":{"size":"1280x720"},"runs":{"a":{"fps":27.4,"minutes":31}}}"#
            .write(to: PresetStore.ownFile, atomically: true, encoding: .utf8)
        let old = PresetStore()
        check(old.mine.first?.picks == Picks(size: "1920x1080", upscaler: "fsr", scale: "0.50", frameGen: true, people: "10%", traffic: "25%") && old.custom?.size == "1280x720" && old.run("a")?.minutes == 31, "a file of the first version is read in full")

        SettingsFile.write("crowd_density", "125%")
        let loud = PresetStore(), busy = Choices(store: loud, defaults: d)
        busy.scale = 2
        let up = busy.picks
        busy.apply(one); busy.set(up)
        check(up.people == "125%" && busy.picks == up && SettingsFile.read("crowd_density") == "125%" && loud.save("BUSY", up) && loud.mine.contains { $0.name == "BUSY" }, "125% from the game's own menu can be kept and picked again")
        busy.scale = 3; busy.apply(safe)
        check(busy.own == busy.picks && busy.preset?.isSafe == true, "own picks are offered while safe is on")
        SettingsFile.write("crowd_density", "50%"); busy.apply(one)
        SettingsFile.write("crowd_density", "10%"); busy.reload()
        check(busy.preset == nil, "a density changed in the game makes it custom")
        try? fm.removeItem(at: Places.settings)
        let bare = Choices(store: PresetStore(), defaults: d)
        for p in s.builtIn where !p.isSafe { bare.apply(p); check(bare.picks.people == "default" && (bare.preset == nil || bare.preset?.picks.tidy == bare.picks), "without the game's settings file \(p.name) claims nothing it can't set") }

        try? "{ broken".write(to: PresetStore.ownFile, atomically: true, encoding: .utf8)
        let after = PresetStore(), aside = try? fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil).first { $0.lastPathComponent.contains("unreadable") }
        check(after.mine.isEmpty && aside.flatMap { try? String(contentsOf: $0, encoding: .utf8) } == "{ broken", "an unreadable file is put aside, not written over")
        performance(dir)
        menu()
        print(failed == 0 ? "all fine" : "\(failed) failed")
        return failed == 0 ? 0 : 1
    }

    private static func gameSelection(_ dir: URL, _ folder: URL, _ adjacent: URL, _ prefs: UserDefaults) {
        let separate = dir.appendingPathComponent("Separate").appendingPathComponent(Portable.exeName)
        let newFolder = dir.appendingPathComponent("Other installation")
        let invalid = newFolder.appendingPathComponent(Portable.exeName)
        for path in [separate.deletingLastPathComponent(), newFolder] {
            try? FileManager.default.createDirectory(at: path, withIntermediateDirectories: true)
        }
        try? Data("MZ".utf8).write(to: separate)
        try? Data("RPF9".utf8).write(to: newFolder.appendingPathComponent("data.rpf"))
        try? Data("bad".utf8).write(to: invalid)
        for urls in [[dir, separate], [separate, dir]] {
            let pair = GameSelection(pair: urls)
            check(pair?.folder.path == folder.path && pair?.executable == separate,
                  "paired drop prioritizes explicit Scarlett with \(urls[0] == dir ? "folder" : "executable") first")
        }
        GameSelection(folder: dir, previousFolder: nil, previousFile: separate)?.save(to: prefs)
        check(prefs.string(forKey: "gameFile") == separate.path && prefs.string(forKey: "gameFolder") == folder.path,
              "first folder keeps an independently selected Scarlett")
        check(GameSelection(folder: folder, previousFolder: folder, previousFile: separate)?.executable == separate,
              "reselecting the same folder preserves the user's executable")
        for pair in [[dir, invalid], [dir, newFolder], [separate, adjacent], [dir, adjacent, separate]] {
            GameSelection(pair: pair)?.save(to: prefs)
        }
        check(prefs.string(forKey: "gameFile") == separate.path && prefs.string(forKey: "gameFolder") == folder.path,
              "invalid or ambiguous drops leave both selections intact")
        GameSelection(folder: newFolder, previousFolder: folder, previousFile: separate)?.save(to: prefs)
        check(prefs.string(forKey: "gameFolder") == newFolder.path && prefs.object(forKey: "gameFile") == nil,
              "changing installations clears a stale Scarlett when the new executable is invalid")
        check(GameSelection(folder: folder, previousFolder: newFolder, previousFile: separate)?.executable?.path == adjacent.path,
              "switching folders auto-detects the new installation's own Scarlett")
    }

    private static func performance(_ dir: URL) {
        let rows = [Reading(time: Date(timeIntervalSince1970: 0), fps: 90, draws: 3000),
                    Reading(time: Date(timeIntervalSince1970: 60), fps: 20, draws: 8000),
                    Reading(time: Date(timeIntervalSince1970: 70), fps: 0, draws: 8000),
                    Reading(time: Date(timeIntervalSince1970: 80), fps: 30, draws: 8000),
                    Reading(time: Date(timeIntervalSince1970: 180), fps: 60, draws: 8000)]
        var stats = RunStats()
        stats.add(Array(rows.dropLast()))
        check(stats.summary == nil && stats.firstReading == rows.first?.time, "wait for three city readings, keeping the launch time")
        stats.add([rows.last!])
        check(stats.summary?.minutes == 2 && abs((stats.summary?.fps ?? 0) - 30) < 0.0001 &&
              stats.summary?.fps == RunStats.summarize(rows)?.fps, "live and saved readings agree on time and harmonic mean")
        let matrix = Matrix()
        matrix.visible = false
        let scene = Scene.speed(28, [26, 28])
        matrix.set(scene)
        let background = matrix.now
        matrix.visible = true
        matrix.set(scene, animated: false)
        check(background == matrix.now && background.contains(1), "inactive launcher keeps the latest graph without animation")
        let url = dir.appendingPathComponent("windows.log")
        let prefix = "2026-12-30T12:39:37.401444Z  INFO larp_gpu::host: "
        let progressLog = dir.appendingPathComponent("shader-startup.log")
        let worker = "2026-12-30T12:39:37.401444Z  INFO larp_gpu::pipeline::make: "
        let batch = prefix + "30.0 fps, 33.3 ms/frame, 18 draws/frame; dropped per frame: 0 without a host pipeline (2428 being made), 0 indirect executions\n"
        try? (worker + "host pipeline workers: started workers=4\n" + batch).write(to: progressLog, atomically: true, encoding: .utf8)
        let startup = LogTail(progressLog)
        let frames = startup.more()
        let tick = frames.first?.time ?? Date()
        check(frames.count == 1 && startup.shaders.current(at: tick)?.pending == 2428 &&
              startup.shaders.current(at: tick)?.count == "2,428" && startup.shaders.current(at: tick.addingTimeInterval(22)) == nil,
              "native shader panel uses the real pending count and expires stale data")
        var state = startup.shaders
        state.frame(" (0 being made)", draws: 11, at: tick)
        check(!state.finished && state.current(at: tick) == nil, "an empty batch leaves the account picker clear")
        state.event("performance advisor: alert shown kind=Shaders summary=Preparing shaders, 1,098 left", at: tick)
        check(state.current(at: tick)?.pending == 1098, "a second shader batch can start after an idle menu")
        state.event("pipelines: the title's render phases are built", at: tick)
        state.frame(" (12 being made)", draws: 10, at: tick)
        check(state.finished && state.current(at: tick) == nil, "in-game shaders cannot reopen startup after release")
        state = startup.shaders
        state.event("performance advisor: alert shown kind=Memory", at: tick)
        check(state.finished && state.current(at: tick) == nil, "the native banner yields to renderer memory warnings")
        state = startup.shaders
        state.frame(" (32 being made)", draws: 5000, at: tick)
        check(state.finished, "gameplay ends startup even on engines missing the final status line")
        let view = CGRect(x: 4, y: 40, width: 1272, height: 718)
        check(ShaderBanner.frame(in: view, on: view, safeTop: 0).map { view.contains($0) && $0.minY > view.midY &&
            !$0.intersects(FPSMeter.frame(in: view, on: view, safeTop: 0) ?? .zero) } == true,
              "shader panel leaves room for FPS, menu and player prompts")
        let draws = prefix + "59.0 fps, 17 ms/frame, 4000 draws/frame\n"
        let timed = prefix + "times between presents over 125 frames: shortest 17 ms, median 40, 95th percentile 49.2, 99th 59; total interval 5000000 us\n"
        try? (draws + timed + String(draws.prefix(12))).write(to: url, atomically: true, encoding: .utf8)
        let tail = LogTail(url)
        check(tail.more().count == 1, "a partial line waits for the remaining log data")
        if let file = try? FileHandle(forWritingTo: url) {
            _ = try? file.seekToEnd()
            try? file.write(contentsOf: Data((String(draws.dropFirst(12)) + timed + draws +
                timed.replacingOccurrences(of: "5000000", with: "6000000") + draws).utf8))
            try? file.close()
        }
        let read = tail.more()
        check(read.count == 3 && read.first?.fps == 25 && read.last?.p95ms == 49.2 &&
              abs((RunStats.summarize(read)?.fps ?? 0) - 375.0 / 16) < 0.0001, "all frames across unequal reporting windows determine FPS")
        let delayed = draws.replacingOccurrences(of: "37.401444", with: "38.901444")
        try? (draws + timed + delayed).replacingOccurrences(of: "\n", with: "\r\n")
            .write(to: url, atomically: true, encoding: .utf8)
        let late = LogTail(url).more()
        check(late.count == 2 && late.last?.completeCityWindow == false, "stale timing is discarded on CRLF logs")
        check(RunStats.summarize(Array(repeating: read, count: 7).flatMap { $0 })?.minutes == 2,
              "only the duration of complete city windows counts")
    }

    /// The names the plugin knows, by the kind of row they need: they are in Gun.h, Build.h, Tricks.h and Games.h.
    private static let sandbox: [String: [String]] = [
        "act": ["undo", "cleartoys", "calm", "setramp", "setjump", "setsky", "setpyramid", "sethay", "settower", "setparty", "setring", "setdomino", "ride", "clowncar", "stopgame", "bowling", "zombies", "bombcar", "lava", "fight"],
        "toggle": ["build", "rampkey", "allsizes", "sticky", "airwalk", "waterwalk", "stoptime", "rewind", "hornpush", "floaty", "enemies"],
        "step": ["mysize", "teama", "teamb", "teamsize", "chaosmode", "guards"], "choice": (1...19).map { "gun:\($0)" }]

    private static func menu() {
        let m = MenuModel(store: nil)
        var sent: [String] = []
        m.send = { sent.append($0) }
        check(m.pages.values.allSatisfy { p in p.rows.allSatisfy { if case .page(let to) = $0.kind { return m.pages[to]?.title == $0.title } else { return true } } }, "every page of the menu opens, under the same name")

        // All of Sandbox, page by page.
        var open = ["sandbox"], seen: Set<String> = [], rows: [(page: String, entry: Entry)] = []
        while let p = open.popLast() {
            seen.insert(p)
            for e in m.pages[p]?.rows ?? [] { rows.append((p, e)); if case .page(let to) = e.kind { open.append(to) } }
        }
        let own = rows.map(\.entry).filter { if case .page = $0.kind { return false } else { return !$0.listed } }
        var found: [String: [String]] = [:]
        for e in own {
            let right: Bool
            switch e.kind {
            case .act(let l): found["act", default: []].append(e.id); right = l == "do " + e.id
            case .toggle(let k): found["toggle", default: []].append(e.id); right = k == e.id
            case .step(let k, let v, let n): found["step", default: []].append(e.id); right = k == e.id && v.count == n.count
            case .choice(let k, let v): found["choice", default: []].append(e.id); right = "\(k):\(v)" == e.id
            default: right = false
            }
            if !right { check(false, "\(e.id) sends its own name") }
        }
        check(found.mapValues { $0.sorted() } == sandbox.mapValues { $0.sorted() }, "Sandbox has everything the plugin knows, each once and as the right kind")
        let main = m.pages["main"]!.rows.map(\.id)
        check(main.firstIndex(of: "page:sandbox") == main.firstIndex(of: "page:fun").map { $0 + 1 }, "Sandbox comes right after Fun")
        let elsewhere = Set(m.pages.filter { !seen.contains($0.key) }.flatMap(\.value.rows).map(\.id))
        check(own.filter { elsewhere.contains($0.id) }.map(\.id) == ["calm"], "its names mean nothing else in the menu")
        let titles = rows.filter { !$0.entry.listed }.map(\.entry.title)
        check(Set(titles).count == titles.count, "no two things in Sandbox have the same title")
        // The foot is cut off where it ends: 332 pt, less the row's number on pages that scroll.
        let font = NSFont.monospacedSystemFont(ofSize: 11, weight: .medium)
        let long = rows.filter { !$0.entry.listed && NSAttributedString(string: $0.entry.about.uppercased(), attributes: [.font: font, .kern: 0.8]).size().width > (m.pages[$0.page]!.rows.count > 10 ? 266 : 312) }
        check(long.isEmpty, "every explanation fits the foot of the menu" + (long.isEmpty ? "" : ": " + long.map(\.entry.about).joined(separator: ", ")))
        check(own.filter { $0.about.isEmpty }.map(\.id) == ["teama", "teamb", "teamsize"], "everything but the teams says what it does")

        func choose(_ ids: String...) { for id in ids { for _ in m.rows where m.selected?.id != id { m.heard("key down") }; if m.selected?.id == id { m.heard("key pick") } } }
        func on() -> [String] { m.rows.filter(m.isOn).map(\.id) }
        m.heard("open"); choose("page:sandbox", "page:gun", "gun:5")
        check(sent == ["set gun 5"] && on() == ["gun:5"], "a choice switches itself on")
        choose("gun:16")
        check(sent.last == "set gun 16" && on() == ["gun:16"], "and the one before it off")
        choose("gun:16")
        check(sent == ["set gun 5", "set gun 16", "set gun 0"] && on().isEmpty, "picked again it sends 0")
        m.heard("state gun=7 mysize=1 clock=12:00")
        check(on() == ["gun:7"], "it shows what the game says")
        m.heard("key back"); choose("page:tricks", "mysize"); m.heard("key back"); choose("page:games", "page:fight", "fight")
        check(sent.suffix(2) == ["set mysize 1.5", "do fight"], "values and actions send what the plugin reads")

        let toys = m.pages["toybox"]!.rows.compactMap { e -> (String, [Entry])? in if case .page(let p) = e.kind { return (p, m.pages[p]?.rows ?? []) } else { return nil } }
        let things = toys.flatMap(\.1)
        check((8...10).contains(toys.count) && (80...130).contains(things.count), "the toy box is filled (\(things.count) toys on \(toys.count) pages)")
        check(toys.allSatisfy { g in !g.1.isEmpty && Set(g.1.map(\.id)).count == g.1.count } && Set(things.map(\.title)).count == things.count, "each toy and each title is there once")
        check(things.allSatisfy { if case .act(let l) = $0.kind { return l.range(of: "^toy [0-9A-F]{16} [^ ].*$", options: .regularExpression) != nil && l.hasSuffix(" " + $0.title) } else { return false } }, "every toy has a key of 16 digits")
        let bare = #"{"vehicles":[["A",[["B","4892BE1F9E76DE37"]]]],"people":[],"weapons":[["C",[["D","63701876"]],false]],"places":[["E",[["F",1,2,0]]]],"weather":[["G","g"]]"#
        let without = try? JSONDecoder().decode(MenuModel.Lists.self, from: Data((bare + "}").utf8)), with = try? JSONDecoder().decode(MenuModel.Lists.self, from: Data((bare + #","toys":[["H",[["I","69A90EE1885248A2"]]]]}"#).utf8))
        check(without?.vehicles.count == 1 && without?.toys == nil && with?.toys?.first?.things.first?.key == "69A90EE1885248A2", "lists.json is read with toys and without")
        check(m.find("bowling ball").first?.title == "Bowling ball" && m.find("grapple").first?.id == "gun:16", "toys and choices are found by search")

        m.heard("key close")
        m.heard("closed")
        check(!m.showing, "nothing is over the game while there is nothing to say")
        m.heard("hud Wave 2, 7 left")
        check(m.hud == "Wave 2, 7 left" && m.showing && !m.open, "the game's line shows with the menu closed")
        m.heard("note Strike"); m.heard("open"); m.heard("closed")
        check(m.hud == "Wave 2, 7 left" && m.note == "Strike", "a note and the menu leave it alone")
        m.heard("hud ")
        check(m.hud.isEmpty, "it goes when the game takes it away")
        m.heard("hud 58 km/h"); m.lost()
        check(m.hud.isEmpty, "and when the link to the game is gone")
    }
}
