import AppKit
import Combine

// Everything outside the window: where files are (Places), the two density lines in the game's settings.ini
// (SettingsFile), the frame rates in vodka's log (LogTail, Summary), and starting, watching and stopping the game (Game).
//
// The game is a child process of run_with_eb_shim.sh and must outlive this app, so its output goes to a file, not a pipe.
// Game.look() picks up a game that is already running.

/// Where everything lives. The launcher script stays the one place that knows how to start the game.
enum Places {
    static let env = ProcessInfo.processInfo.environment
    static let home = FileManager.default.homeDirectoryForCurrentUser
    static var layer: URL { Portable.engine }
    static func isLayer(_ u: URL) -> Bool {
        ["run_with_eb_shim.sh", "ethanol/runtime/vodka.exe"].allSatisfy { FileManager.default.fileExists(atPath: u.appendingPathComponent($0).path) }
    }
    static var state: URL { env["GTA6_M5_STATE"].map { URL(fileURLWithPath: $0) } ?? Portable.root.appendingPathComponent("Story") }
    static var logs: URL { env["GTA6_M5_LOGS"].map { URL(fileURLWithPath: $0) } ?? Portable.logs.appendingPathComponent("Story") }
    static var settings: URL { state.appendingPathComponent("data/7952987A/settings.ini") }
    /// Our own menu: ViceHook and EthanolMenu.asi, which writes where to reach it into link.txt.
    static var menuMods: URL { Portable.menu }
    static var menuLink: URL { menuMods.appendingPathComponent("link.txt") }
    static var output: URL { logs.appendingPathComponent("ethanol_app.log") }
}

/// Two lines of the game's own settings file. Everything else in it stays as it is.
enum SettingsFile {
    static let steps = ["0%", "10%", "25%", "40%", "50%", "65%", "75%", "85%", "default"]
    /// The game's own menu (F10) also has these two. The cards show them at the last dot.
    static let allowed = steps + ["125%", "150%"]
    /// Through NSString: Swift counts a Windows line end as one character and would not split there.
    private static func split(_ s: String) -> [String] { (s as NSString).components(separatedBy: "\n") }
    static func read(_ key: String) -> String? {
        guard let s = try? String(contentsOf: Places.settings, encoding: .utf8) else { return nil }
        for line in split(s) {
            let p = line.split(separator: "=", maxSplits: 1).map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            if p.count == 2, p[0] == key { return p[1] == "100%" ? "default" : p[1] }
        }
        return nil
    }
    @discardableResult static func write(_ key: String, _ value: String) -> Bool {
        guard let s = try? String(contentsOf: Places.settings, encoding: .utf8) else { return false }
        var lines = split(s), found = false
        for i in lines.indices where !found {
            let p = lines[i].split(separator: "=", maxSplits: 1)
            if p.count == 2, p[0].trimmingCharacters(in: .whitespaces) == key {
                lines[i] = "\(key) = \(value)" + (lines[i].hasSuffix("\r") ? "\r" : "")
                found = true
            }
        }
        guard found else { return false }
        return (try? lines.joined(separator: "\n").write(to: Places.settings, atomically: true, encoding: .utf8)) != nil
    }
}

/// Which menu the game gets: none, ours, or the user's own mods folder with Funny Menu.
enum Menu: Int, CaseIterable {
    case off, ethanol, funny
    var name: String { ["OFF", "ETHANOL", "FUNNY"][rawValue] }
    var options: [String] { [[], ["--menu"], ["--mods"]][rawValue] }
}

struct Reading {
    let time: Date, fps: Double, draws: Int
    var windowSeconds: Double? = nil
    var p95ms: Double? = nil
    var completeCityWindow = true
}

/// Reads the frame rates vodka writes to its log every five seconds.
final class LogTail {
    let url: URL
    private var at: UInt64 = 0
    private var rest = Data()
    private var pending: (time: Date, frames: Double, seconds: Double, p95: Double)?
    private(set) var shaders = ShaderStartup()
    private var wasCity = false
    private var timed = false
    init(_ url: URL) { self.url = url }
    private static let line = try! NSRegularExpression(pattern: #"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d+)Z.*?larp_gpu::host.*? ([0-9.]+) fps,.*?(\d+) draws/frame"#)
    private static let stamp: ISO8601DateFormatter = {
        let formatter = ISO8601DateFormatter()
        formatter.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        return formatter
    }()
    private static let interval = try! NSRegularExpression(pattern: #"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d+)Z.*?larp_gpu::host.*?times between presents over (\d+) frames: .*?95th percentile ([0-9.]+),.*?total interval (\d+) us"#)

    func more() -> [Reading] {
        guard let f = try? FileHandle(forReadingFrom: url) else { return [] }
        defer { try? f.close() }
        try? f.seek(toOffset: at)
        guard let d = try? f.readToEnd(), !d.isEmpty else { return [] }
        at += UInt64(d.count)
        rest.append(d)
        guard let end = rest.lastIndex(of: 10) else { return [] }
        let s = String(decoding: rest[rest.startIndex...end], as: UTF8.self)
        rest = Data(rest[(end + 1)...])
        return s.split(whereSeparator: \.isNewline).compactMap { raw in
            if !shaders.finished && (raw.contains("larp_gpu::pipeline::make:") ||
                raw.contains("larp_gpu::overlay::advisor:") || raw.contains("DLSS: first frame evaluated")),
                let z = raw.firstIndex(of: "Z"), let t = Self.stamp.date(from: String(raw[...z])) {
                shaders.event(raw, at: t)
            }
            let timing = raw.contains("times between presents")
            guard timing || raw.contains("draws/frame") else { return nil }
            let l = String(raw), n = l as NSString
            if timing {
                timed = true
                pending = nil
                if let m = Self.interval.firstMatch(in: l, range: NSRange(location: 0, length: n.length)),
                   let t = Self.stamp.date(from: n.substring(with: m.range(at: 1)) + "Z"),
                   let frames = Double(n.substring(with: m.range(at: 2))), frames > 0,
                   let p95 = Double(n.substring(with: m.range(at: 3))),
                   let us = Double(n.substring(with: m.range(at: 4))), us > 0 {
                    pending = (t, frames, us / 1_000_000, p95)
                }
                return nil
            }
            guard let m = Self.line.firstMatch(in: l, range: NSRange(location: 0, length: n.length)),
                  let t = Self.stamp.date(from: n.substring(with: m.range(at: 1)) + "Z"),
                  let fps = Double(n.substring(with: m.range(at: 2))), let draws = Int(n.substring(with: m.range(at: 3))) else { return nil }
            shaders.frame(raw, draws: draws, at: t)
            defer { pending = nil; wasCity = draws > 3000 }
            if let p = pending, (0..<1).contains(t.timeIntervalSince(p.time)) {
                return Reading(time: t, fps: p.frames / p.seconds, draws: draws, windowSeconds: p.seconds,
                               p95ms: p.p95, completeCityWindow: wasCity && draws > 3000)
            }
            return Reading(time: t, fps: fps, draws: draws, completeCityWindow: !timed)
        }
    }
}

struct Summary {
    let fps: Double, minutes: Int
}

/// Use total presented frames divided by time. Legacy logs only have short samples.
struct RunStats {
    private var start: Date?, end: Date?
    private var count = 0, secondsPerFrame = 0.0
    private var frames = 0.0, seconds = 0.0
    private(set) var firstReading: Date?

    mutating func add(_ batch: [Reading]) {
        if firstReading == nil { firstReading = batch.first?.time }
        // Only the city counts. Menus and loading screens draw almost nothing.
        for r in batch where r.completeCityWindow && r.draws > 3000 && r.fps > 0 {
            if let length = r.windowSeconds {
                if seconds == 0 { count = 0; start = nil }
                frames += r.fps * length
                seconds += length
            } else if seconds > 0 { continue }
            if start == nil { start = r.time }
            end = r.time
            count += 1
            secondsPerFrame += 1 / r.fps
        }
    }

    var summary: Summary? {
        guard count >= 3, let start, let end else { return nil }
        let elapsed = seconds > 0 ? seconds : end.timeIntervalSince(start)
        return Summary(fps: seconds > 0 ? frames / seconds : Double(count) / secondsPerFrame,
                       minutes: max(1, Int((elapsed / 60).rounded())))
    }

    static func summarize(_ readings: [Reading]) -> Summary? {
        var stats = RunStats()
        stats.add(readings)
        return stats.summary
    }
}

final class Game: ObservableObject {
    enum Phase: Equatable { case ready, starting, running, stopping, failed(String) }
    @Published private(set) var phase = Phase.ready
    @Published private(set) var fps: Int?
    @Published private(set) var shaderStatus: ShaderStartup.Status?
    @Published private(set) var history: [Double] = []
    @Published private(set) var average: Double?
    @Published private(set) var p95ms: Double?
    @Published private(set) var since: Date?
    @Published private(set) var last: Summary?
    @Published private(set) var heat = ProcessInfo.processInfo.thermalState
    @Published private(set) var clock = Date()

    private(set) var openingRun = false
    private var replay: ReplayMonitor?
    var liveReplay: ReplayMonitor? {
        guard openingRun, !communityRun, phase == .running, process?.isRunning == true,
              let current = replay, current.available, Self.multiplayerActive(Self.openingRoot) else { return nil }
        return current
    }
    func switchTo(_ selection: String, from source: ReplayMonitor) -> Bool {
        guard liveReplay === source else { return false }
        let sent = source.request(selection)
        replayNotice = source.notice
        return sent
    }
    private var pickerScheduled = false
    @Published private(set) var replayNotice: String?
    static var hasReplaySave: Bool {
        let saves = Portable.root.appendingPathComponent("Story/data/7952987A/saves")
        let walker = FileManager.default.enumerator(at: saves, includingPropertiesForKeys: [.fileSizeKey])
        while let f = walker?.nextObject() as? URL {
            if f.lastPathComponent == "0", f.deletingLastPathComponent().deletingLastPathComponent().lastPathComponent.hasPrefix("SARC"),
               let bytes = try? f.resourceValues(forKeys: [.fileSizeKey]).fileSize, bytes > 0 { return true }
        }
        return false
    }
    private(set) var communityRun = false
    static var openingRoot: URL { Portable.support.appendingPathComponent("Prologue") }
    static var openingLogs: URL { Portable.logs.appendingPathComponent("Prologue") }
    private(set) var fasterRun = false
    private var fasterHost: URL?
    private var fasterWaitStarted: Date?
    private var fasterHostReady = false
    private var failedHost = false

    // Only the launcher-owned, isolated FasterMP process may be stopped here.
    // Wait for the title or a rendered frame before starting the deadline.
    enum FasterBoot: Equatable { case waiting, installed, failed }
    static func fasterBoot(_ text: String, elapsed: TimeInterval) -> FasterBoot {
        if text.contains("host: not installed") { return .failed }
        if text.contains("host: installed") || text.contains("existing mod API v4 runner") { return .installed }
        return elapsed >= 15 ? .failed : .waiting
    }
    @Published private(set) var fasterStatus = ""
    static func fasterState(_ text: String) -> String {
        if text.contains("host: not installed") { return "FasterMP unavailable" }
        if text.contains("host: installed") || text.contains("existing mod API v4 runner") { return "FasterMP · F8 for servers" }
        if text.contains("host: title verified") { return "FasterMP · Waiting for game" }
        return "Starting FasterMP"
    }
    private var output: URL {
        openingRun ? Self.openingLogs.appendingPathComponent("opening.log") : communityRun ? Portable.logs.appendingPathComponent(fasterRun ? "faster.log" : "multiplayer.log") : Places.output
    }
    private var process: Process?
    private var presentation: OnlinePresentation?
    private var foreignPid: pid_t?
    private var tail: LogTail?
    var rendererLog: URL? { tail?.url }
    private(set) var latestReading: Reading?
    private var stats = RunStats()
    private var timer: Timer?
    private var activity: NSObjectProtocol?
    private var stopAsked: Date?
    private var watch: AnyCancellable?
    private var runKey = ""
    /// Told once a run from this app is over and was long enough to count.
    var played: ((String, Summary) -> Void)?

    var busy: Bool { switch phase { case .starting, .running, .stopping: return true; default: return false } }
    @Published private(set) var needsSetup = false
    func refreshSetup() {
        let missing = Portable.enabled && !Portable.ready
        if missing != needsSetup { needsSetup = missing }
    }
    var layerMissing: Bool { !Places.isLayer(Places.layer) }

    init(live: Bool = true) {
        guard live else { return }
        refreshSetup()
        watch = NotificationCenter.default.publisher(for: ProcessInfo.thermalStateDidChangeNotification).receive(on: RunLoop.main)
            .sink { [weak self] _ in self?.heat = ProcessInfo.processInfo.thermalState }
        loadLast()
        look()
    }

    @Published private(set) var suspended = false
    @Published private(set) var resumeNotice: String?
    private var hold: StoryHold?
    private var ignoreIntervalThrough: Date?
    var canSuspend: Bool {
        StoryHold.allowed(online: communityRun,
            local: process?.isRunning == true && hold?.transitioning == false && !suspended,
            live: phase == .running, compiling: shaderStatus != nil,
            age: latestReading.map { Date().timeIntervalSince($0.time) } ?? .infinity)
    }

    func toggleSuspend() {
        if suspended { wakeStory(show: true); return }
        guard canSuspend, let process, let hold, let log = rendererLog else { return }
        resumeNotice = "Hiding the game…"
        presentation = nil
        hold.pause(log: log, owner: process) { [weak self, weak hold] held in
            guard let self, self.hold === hold else { return }
            self.resumeNotice = held ? nil : "Couldn’t pause safely. Try again with the game visible."
            self.suspended = held
            if held {
                self.latestReading = nil
                self.fps = nil
                self.p95ms = nil
                if let window = (NSApp.delegate as? AppDelegate)?.window {
                    if window.isMiniaturized { window.deminiaturize(nil) }
                    window.makeKeyAndOrderFront(nil)
                    NSApp.activate(ignoringOtherApps: true)
                }
            }
        }
    }

    @discardableResult func wakeStory(show: Bool) -> Bool {
        let began = hold?.started
        guard hold?.resume(show: show) != false else {
            resumeNotice = "Couldn’t resume. Try Resume again."
            return false
        }
        if let began {
            if let since { self.since = since.addingTimeInterval(Date().timeIntervalSince(began)) }
            // Exclude the sample straddling a pause from FPS and preset history.
            ignoreIntervalThrough = Date()
        }
        resumeNotice = nil
        suspended = false
        return true
    }

    // MARK: start

    /// `key` names the settings, so the speed of this run can be shown next to them later.
    func start(_ options: [String], key: String = "", community: OnlineLaunch? = nil, faster: Bool = false, fasterTarget: String? = nil, selectPlayer: Bool = false, opening: Bool = false, checkpoint: String? = nil) {
        guard checkpoint == nil || opening else { return }
        guard !opening || (Portable.enabled && !faster && community == nil) else { return }
        guard !busy else { return }
        if Portable.enabled {
            guard !faster || (community == nil && Portable.fasterFiles) else {
                phase = .failed("Check FasterMP in Online before playing.")
                return
            }
            guard community == nil ? Portable.ready : Portable.onlineReady else {
                (NSApp.delegate as? AppDelegate)?.openSetup()
                return
            }
            do { try Portable.prepareEngine(storyMenu: !opening && community == nil && !faster && options.contains("--menu")) }
            catch { phase = .failed("Check the built-in engine and Story menu."); return }
        }
        if layerMissing { phase = .failed("Reinstall Ethanol to restore the built-in engine."); return }
        look()
        guard !busy else { return }
        let fm = FileManager.default
        openingRun = opening
        replay = checkpoint.flatMap { ReplayMonitor(selection: $0, root: Self.openingRoot) }
        guard checkpoint == nil || replay != nil else { phase = .failed("Select a mission checkpoint."); return }
        replayNotice = replay?.notice
        fasterRun = faster
        communityRun = community != nil || faster
        let fasterID = UUID().uuidString
        fasterHost = faster ? Portable.faster.appendingPathComponent("Sessions/\(fasterID)/mods/sixm-host.log") : nil
        fasterStatus = faster ? Self.fasterState("") : ""
        try? fm.createDirectory(at: output.deletingLastPathComponent(), withIntermediateDirectories: true)
        if !communityRun && !opening { try? fm.removeItem(at: Places.menuLink) }
        // A file, not a pipe: the game must outlive this app.
        guard let out = ClientPrivacy.openLog(output) else { phase = .failed("The log folder can't be written to."); return }
        let p = Process()
        p.standardInput = FileHandle.nullDevice
        if opening {
            guard let script = Bundle.main.url(forResource: "opening", withExtension: "py") else { phase = .failed("Reinstall Ethanol to restore the opening mission."); return }
            p.executableURL = Portable.python
            p.arguments = ["-IBu", script.path] + Portable.storyOptions(options.filter { $0 != "--menu" && $0 != "--mods" })
        } else if faster {
            guard let script = Bundle.main.url(forResource: "faster", withExtension: "py"),
                  let app = NSApp.delegate as? AppDelegate else { phase = .failed("Reinstall Ethanol."); return }
            p.executableURL = Portable.python
            var launchArgs = ["-IBu", script.path, "--session", fasterID] + app.choices.onlineDisplayOptions
            if let target = fasterTarget {
                let bytes = Data(target.utf8)
                guard !bytes.isEmpty && bytes.count <= 512 else { phase = .failed("Check the selected server."); return }
                let pipe = Pipe()
                do {
                    try pipe.fileHandleForWriting.write(contentsOf: bytes)
                    try pipe.fileHandleForWriting.close()
                } catch { phase = .failed("Could not start FasterMP."); return }
                p.standardInput = pipe
                launchArgs.append("--join-stdin")
                if selectPlayer && target.hasSuffix(" free") { launchArgs.append("--select-player") }
            }
            p.arguments = launchArgs
        } else if let join = community, let client = Bundle.main.url(forResource: "community", withExtension: "py") {
            p.executableURL = Portable.enabled ? Portable.python : URL(fileURLWithPath: "/opt/homebrew/bin/python3")
            p.arguments = ["-IB", client.path] + join.arguments
            do { p.standardInput = try join.input() }
            catch { phase = .failed("Could not prepare the Online session."); return }
        } else if communityRun {
            phase = .failed("The VI:MP launcher is missing.")
            return
        } else {
            p.executableURL = URL(fileURLWithPath: "/bin/bash")
            p.arguments = [Places.layer.appendingPathComponent("run_with_eb_shim.sh").path] + (Portable.enabled ? Portable.storyOptions(options) : options)
        }
        var environment = ClientPrivacy.childEnvironment()
        if Portable.enabled { environment.merge(Portable.environment()) { _, new in new } }
        environment["LARP_PERF_OVERLAY"] = "0"
        environment["MTL_HUD_ENABLED"] = "0"
        environment["ETHANOL_SHADER_PANEL"] = "1"
        // Use the icon from the exact launching bundle, even after relocation.
        environment["ETHANOL_DOCK_ICON"] = Bundle.main.path(forResource: "AppIcon", ofType: "icns")
        environment["RUST_LOG"] = "info"
        hold = (communityRun || opening) ? nil : StoryHold()
        if let hold { environment["ETHANOL_STORY_HOLD"] = hold.request.path }
        if let replay {
            environment["ETHANOL_CHECKPOINT"] = replay.selection
            environment["ETHANOL_REPLAY_ID"] = replay.id
        }
        p.environment = environment
        p.currentDirectoryURL = Places.layer
        p.standardOutput = out
        p.standardError = out
        p.terminationHandler = { [weak self] p in
            let code = p.terminationStatus
            DispatchQueue.main.async { self?.ended(code) }
        }
        do { try p.run() } catch { phase = .failed("The launcher script could not be started."); return }
        try? out.close()
        process = p
        if let join = community {
            presentation = OnlinePresentation(session: join.session)
        } else if faster {
            presentation = OnlinePresentation(session: fasterID)
        } else if !communityRun {
            presentation = OnlinePresentation(storyFolder: opening ? Self.openingLogs : Places.logs)
        }
        runKey = key
        begin(.starting)
    }

    /// Picks up a game that is already running, started from Terminal or before this app was reopened.
    func look() {
        guard !busy, let pid = Self.gamePids().first else { return }
        foreignPid = pid
        replay = nil
        replayNotice = nil
        fasterRun = Self.multiplayerActive(Portable.faster)
        fasterHost = nil
        fasterStatus = fasterRun ? "FasterMP" : ""
        communityRun = fasterRun || Self.multiplayerActive(Portable.mp)
        openingRun = !communityRun && Self.multiplayerActive(Self.openingRoot)
        tail = communityRun ? nil : newestLog().map(LogTail.init)
        begin(.starting)
        poll()
    }

    private func begin(_ p: Phase) {
        phase = p
        failedHost = false
        fasterHostReady = false
        fasterWaitStarted = nil
        shaderStatus = nil
        latestReading = nil
        fps = nil; history = []; average = nil; p95ms = nil; stats = RunStats(); since = Date(); stopAsked = nil
        activity = ProcessInfo.processInfo.beginActivity(options: .userInitiatedAllowingIdleSystemSleep, reason: "The game runs from here")
        let t = Timer(timeInterval: replay == nil ? 2 : 0.65, repeats: true) { [weak self] _ in self?.poll() }
        t.tolerance = replay == nil ? 0.5 : 0.10
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    private func poll() {
        guard busy else { return }
        if suspended {
            if hold?.renderer?.isTerminated == true { wakeStory(show: false) }
            return
        }
        clock = Date()
        if let replay, openingRun, process?.isRunning == true, !communityRun, phase != .stopping {
            replay.poll()
            if replayNotice != replay.notice { replayNotice = replay.notice }
            if replay.wantsPicker && !pickerScheduled && liveReplay === replay {
                pickerScheduled = true
                DispatchQueue.main.async { [weak self] in
                    guard let self else { return }
                    self.pickerScheduled = false
                    guard self.liveReplay === replay, replay.wantsPicker else { return }
                    (NSApp.delegate as? AppDelegate)?.presentLivePicker(replay, automatic: true)
                }
            }
        }
        if fasterRun, communityRun, let source = fasterHost, process?.isRunning == true,
           !fasterHostReady, phase != .stopping {
            var text = ""
            if let stream = try? FileHandle(forReadingFrom: source) {
                defer { try? stream.close() }
                text = (try? stream.read(upToCount: 65536)).map { String(decoding: $0, as: UTF8.self) } ?? ""
            }
            if fasterWaitStarted == nil, text.contains("host: title verified") || latestReading != nil {
                fasterWaitStarted = clock
            }
            let elapsed = fasterWaitStarted.map { clock.timeIntervalSince($0) } ?? 0
            let state = Self.fasterState(text)
            if state != fasterStatus { fasterStatus = state }
            switch Self.fasterBoot(text, elapsed: elapsed) {
            case .installed: fasterHostReady = true
            case .waiting: break
            case .failed:
                failedHost = true
                stop()
                return
            }
        }
        if let pid = foreignPid, kill(pid, 0) != 0 { ended(0); return }
        if tail == nil, let path = field("Renderer   : ") ?? field("Vodka Log  : ") { tail = LogTail(URL(fileURLWithPath: path)) }
        if let log = tail?.url { presentation?.poll(log: log) }
        if let batch = tail?.more(), !batch.isEmpty {
            let new = resumedReadings(batch)
            if new.isEmpty { return }
            stats.add(new)
            if foreignPid != nil && since != stats.firstReading { since = stats.firstReading }
            let recent = new.suffix(Matrix.historyCols)
            history = Array(history.suffix(Matrix.historyCols - recent.count)) + recent.map(\.fps)
            latestReading = new.last
            fps = Int(new.last!.fps.rounded())
            p95ms = new.last?.p95ms
            average = stats.summary?.fps
            if phase == .starting { phase = .running }
        }
        let shaders = phase == .stopping ? nil : tail?.shaders.current(at: clock)
        if shaders != shaderStatus { shaderStatus = shaders }
        if let asked = stopAsked, Date().timeIntervalSince(asked) > 10 {
            stopAsked = Date()
            // Stop only this app's private Wine prefix, including after reattachment.
            stopProfile()
        }
    }

    private func resumedReadings(_ batch: [Reading]) -> [Reading] {
        guard let wake = ignoreIntervalThrough else { return batch }
        let current = batch.filter { $0.time > wake }
        guard !current.isEmpty else { return [] }
        ignoreIntervalThrough = nil
        return Array(current.dropFirst())
    }

    // MARK: stop

    func stop() {
        guard busy, phase != .stopping, wakeStory(show: false) else { return }
        presentation = nil
        shaderStatus = nil
        phase = .stopping
        stopAsked = Date()
        stopProfile()
    }

    private static func multiplayerActive(_ base: URL) -> Bool {
        let file = base.appendingPathComponent("active.lock")
        let fd = Darwin.open(file.path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
        guard fd >= 0 else { return false }
        defer { Darwin.close(fd) }
        return flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK
    }

    private func stopProfile() {
        let runner = Portable.runtime.appendingPathComponent("free-wine/wswine.bundle/bin/wine").path
        let prefix = (openingRun ? Self.openingRoot : fasterRun ? Portable.faster : communityRun ? Portable.mp : Portable.runtime).appendingPathComponent("free-prefix").path
        let p = Process()
        p.executableURL = URL(fileURLWithPath: runner).deletingLastPathComponent().appendingPathComponent("wineserver")
        p.arguments = ["-k"]
        p.environment = ClientPrivacy.childEnvironment().merging(["WINEPREFIX": prefix, "WINEARCH": "win64", "WINEMSYNC": "1", "WINEESYNC": "0", "SikarugirAppWine11": "1"]) { $1 }
        if Portable.enabled {
            p.environment?["DYLD_FALLBACK_LIBRARY_PATH"] = Portable.runtime.appendingPathComponent("free-wine/wswine.bundle/lib").path
        }
        try? p.run()
    }

    private func ended(_ code: Int32) {
        guard busy else { return }
        hold?.finish()
        hold = nil
        suspended = false
        resumeNotice = nil
        if let new = tail?.more() { stats.add(resumedReadings(new)) }
        ignoreIntervalThrough = nil
        let asked = stopAsked != nil
        timer?.invalidate(); timer = nil
        if let a = activity { ProcessInfo.processInfo.endActivity(a) }
        presentation = nil
        shaderStatus = nil
        latestReading = nil
        activity = nil; process = nil; foreignPid = nil; tail = nil; stopAsked = nil; since = nil
        if let s = stats.summary { last = s; if !runKey.isEmpty { played?(runKey, s) } }
        runKey = ""
        if fasterRun && failedHost {
            phase = .failed("FasterMP failed to start. Story stays separate.")
        } else {
            phase = asked || code == 0 ? .ready : .failed(reason(code))
        }
    }

    private func reason(_ code: Int32) -> String {
        let out = (try? String(contentsOf: output, encoding: .utf8)) ?? ""
        if openingRun, replay != nil { return "Replay stopped. Check your Story save or try another checkpoint." }
        if openingRun { return "Opening mission stopped (code \(code)). Check the game and runtime in Setup." }
        if fasterRun && out.contains("failed verification") { return "Verify FasterMP in Online." }
        if fasterRun { return "FasterMP stopped (code \(code)). See Online for setup." }
        return ClientPrivacy.launchError(out, code: code, multiplayer: communityRun)
    }

    // MARK: looking things up

    private func field(_ name: String) -> String? {
        guard let f = try? FileHandle(forReadingFrom: output), let d = try? f.read(upToCount: 16384) else { return nil }
        for l in String(decoding: d, as: UTF8.self).split(separator: "\n") { if let r = l.range(of: name) { return String(l[r.upperBound...]) } }
        return nil
    }

    private func logs() -> [URL] {
        let all = (try? FileManager.default.contentsOfDirectory(at: openingRun ? Self.openingLogs : Places.logs, includingPropertiesForKeys: nil)) ?? []
        return all.filter { $0.lastPathComponent.hasPrefix("vodka_2") }.sorted { $0.lastPathComponent > $1.lastPathComponent }
    }
    private func newestLog() -> URL? { logs().first }

    private func loadLast() {
        DispatchQueue.global(qos: .utility).async { [weak self] in
            guard let self else { return }
            for u in self.logs().prefix(8) {
                if let s = RunStats.summarize(LogTail(u).more()) { DispatchQueue.main.async { if self.last == nil { self.last = s } }; return }
            }
        }
    }

    static func gamePids() -> [pid_t] {
        let p = Process(), pipe = Pipe()
        p.executableURL = URL(fileURLWithPath: "/bin/ps")
        p.arguments = ["-wwaxo", "pid=,comm="]
        p.environment = ClientPrivacy.childEnvironment()
        p.standardOutput = pipe
        guard (try? p.run()) != nil else { return [] }
        let d = pipe.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        let exe = Places.layer.appendingPathComponent("ethanol/runtime/vodka.exe").resolvingSymlinksInPath().path
        let windows = "z:" + exe.lowercased().replacingOccurrences(of: "/", with: "\\")
        return String(decoding: d, as: UTF8.self).split(separator: "\n").compactMap { l in
            let row = l.split(separator: " ", maxSplits: 1)
            guard row.count == 2, row[1].trimmingCharacters(in: .whitespaces).lowercased() == windows else { return nil }
            return pid_t(row[0])
        }
    }

    /// For pictures of the app.
    func pretend(_ p: Phase, history h: [Double] = [], last l: [Reading] = [], minutes: Double = 0) {
        p95ms = p == .running ? 47.8 : nil
        phase = p; history = h; fps = h.last.map { Int($0.rounded()) }; clock = Date(); since = clock.addingTimeInterval(-minutes * 60)
        average = h.isEmpty ? nil : Double(h.count) / h.reduce(0) { $0 + 1 / $1 }
        last = RunStats.summarize(l)
    }
}
