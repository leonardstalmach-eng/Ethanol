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
    static var layer: URL {
        if Portable.enabled { return Portable.engine }
        if let p = UserDefaults.standard.string(forKey: "layer") { return URL(fileURLWithPath: p) }
        return URL(fileURLWithPath: Bundle.main.object(forInfoDictionaryKey: "EthanolLayer") as? String ?? "/")
    }
    static func isLayer(_ u: URL) -> Bool {
        ["run_with_eb_shim.sh", "ethanol/runtime/vodka.exe"].allSatisfy { FileManager.default.fileExists(atPath: u.appendingPathComponent($0).path) }
    }
    static var state: URL { env["GTA6_M5_STATE"].map { URL(fileURLWithPath: $0) } ?? home.appendingPathComponent("Library/Application Support/Ethanol/Library/Story") }
    static var logs: URL { env["GTA6_M5_LOGS"].map { URL(fileURLWithPath: $0) } ?? home.appendingPathComponent("Library/Logs/Ethanol/Story") }
    static var settings: URL { state.appendingPathComponent("data/7952987A/settings.ini") }
    /// Our own menu: ViceHook and EthanolMenu.asi, which writes where to reach it into link.txt.
    static var menuMods: URL { env["ETHANOL_MENU"].map { URL(fileURLWithPath: $0) } ?? layer.appendingPathComponent("ethanol/menu/mods") }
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
            if raw.contains("metal frame summary") && raw.contains("winmac_gpu::metal") {
                let clean = raw.replacingOccurrences(of: #"\x1B\[[0-9;]*m"#, with: "", options: .regularExpression)
                let fields = clean.split(separator: " ")
                guard let date = fields.first.flatMap({ Self.stamp.date(from: String($0)) }),
                      let field = fields.first(where: { $0.hasPrefix("fps=") }),
                      let rate = Double(field.dropFirst(4)), rate.isFinite, (0...1000).contains(rate) else { return nil }
                // The new engine doesn't report city draw counts. Never treat a menu as gameplay.
                return Reading(time: date, fps: rate, draws: 0, completeCityWindow: false)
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

    private(set) var communityRun = false
    private var output: URL {
        communityRun ? Places.home.appendingPathComponent("Library/Logs/Ethanol/multiplayer.log") : Places.output
    }
    private var process: Process?
    private var presentation: OnlinePresentation?
    private var foreignPid: pid_t?
    private var tail: LogTail?
    var rendererLog: URL? { metalRun ? nil : tail?.url }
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
    @Published private(set) var metalStory = false
    private(set) var metalRun = false
    private var storyInputs: StoryInputs?
    private var activeRoot: URL?
    func refreshSetup() {
        if metalStory != MetalStory.selected { metalStory = MetalStory.selected }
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

    // MARK: start

    /// `key` names the settings, so the speed of this run can be shown next to them later.
    func start(_ options: [String], key: String = "", community: OnlineLaunch? = nil) {
        guard !busy else { return }
        let managed = community == nil ? MetalStory.selected : Portable.metalOnline
        if Portable.enabled {
            guard community == nil ? Portable.ready : Portable.onlineReady else {
                (NSApp.delegate as? AppDelegate)?.openSetup()
                return
            }
            do { if !managed { try Portable.prepareEngine() } }
            catch { phase = .failed("Check your Engine folder in Setup."); return }
        }
        if !managed && layerMissing { phase = .failed("Choose the Ethanol engine folder to continue."); return }
        look()
        guard !busy else { return }
        guard !Self.multiplayerActive() else {
            phase = .failed("An Online session is already starting. Wait for the game window.")
            return
        }
        let fm = FileManager.default
        communityRun = community != nil
        metalRun = managed
        activeRoot = managed ? MetalStory.root : nil
        try? fm.createDirectory(at: output.deletingLastPathComponent(), withIntermediateDirectories: true)
        if !communityRun && !managed { try? fm.removeItem(at: Places.menuLink) }
        // A file, not a pipe: the game must outlive this app.
        guard let out = ClientPrivacy.openLog(output) else { phase = .failed("The log folder can't be written to."); return }
        let p = Process()
        p.standardInput = FileHandle.nullDevice
        if managed {
            guard let executable = Portable.file, let folder = Portable.directory,
                  let inputs = try? StoryInputs(folder: folder, file: executable, parent: Portable.root)
            else { phase = .failed("Check the game folder, Scarlett and free space."); return }
            storyInputs = inputs
        }
        if managed, community == nil, let inputs = storyInputs {
            p.executableURL = URL(fileURLWithPath: "/bin/bash")
            p.arguments = MetalStory.arguments(root: MetalStory.root, executable: inputs.executable)
        } else if let join = community, let client = Bundle.main.url(forResource: "community", withExtension: "py") {
            p.executableURL = Portable.enabled ? Portable.python : URL(fileURLWithPath: "/opt/homebrew/bin/python3")
            p.arguments = ["-IB", client.path] + join.arguments + (managed ? ["--winmac"] : [])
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
        if managed, let folder = Portable.directory, let executable = Portable.file {
            let hud = UserDefaults.standard.object(forKey: "showFPS") as? Bool ?? true
            environment = ClientPrivacy.childEnvironment().merging(MetalStory.environment(
                root: MetalStory.root, folder: folder, executable: executable, options: options, showFPS: hud
            )) { $1 }
        }
        if managed, communityRun, let inputs = storyInputs, let folder = Portable.directory {
            environment["ETHANOL_PORTABLE_HOME"] = Portable.root.path
            environment["ETHANOL_GAME_DIR"] = folder.path
            environment["ETHANOL_SCARLETT_EXE"] = inputs.executable.path
            // community.py supplies the dedicated prefix and stages only the selected VI:MP release.
            environment.removeValue(forKey: "WINEPREFIX")
            environment["WINMAC_METALFX_FG"] = "0"
        }
        p.environment = environment
        p.currentDirectoryURL = managed ? MetalStory.root : Places.layer
        p.standardOutput = out
        p.standardError = out
        p.terminationHandler = { [weak self] p in
            let code = p.terminationStatus
            DispatchQueue.main.async { self?.ended(code) }
        }
        do { try p.run() } catch { storyInputs = nil; phase = .failed("The launcher script could not be started."); return }
        try? out.close()
        process = p
        if !managed, let join = community {
            presentation = OnlinePresentation(session: join.session)
        } else if !communityRun && !managed {
            presentation = OnlinePresentation()
        }
        if managed { tail = LogTail(output) }
        runKey = key
        begin(.starting)
    }

    /// Picks up a game that is already running, started from Terminal or before this app was reopened.
    func look() {
        guard !busy, let run = Self.runningGames().first else { return }
        activeRoot = run.root
        metalRun = run.root != nil
        foreignPid = run.pid
        communityRun = Self.multiplayerActive()
        tail = metalRun ? LogTail(output) : (communityRun ? nil : newestLog().map(LogTail.init))
        begin(.starting)
        poll()
    }

    private func begin(_ p: Phase) {
        phase = p
        shaderStatus = nil
        latestReading = nil
        fps = nil; history = []; average = nil; p95ms = nil; stats = RunStats(); since = Date(); stopAsked = nil
        activity = ProcessInfo.processInfo.beginActivity(options: .userInitiatedAllowingIdleSystemSleep, reason: "The game runs from here")
        let t = Timer(timeInterval: 2, repeats: true) { [weak self] _ in self?.poll() }
        t.tolerance = 0.5
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    private func poll() {
        guard busy else { return }
        clock = Date()
        if let pid = foreignPid, kill(pid, 0) != 0 { ended(0); return }
        if !metalRun, tail == nil, let path = field("Renderer   : ") ?? field("Vodka Log  : ") { tail = LogTail(URL(fileURLWithPath: path)) }
        if let log = tail?.url { presentation?.poll(log: log) }
        if let new = tail?.more(), !new.isEmpty {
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
            if communityRun {
                // Retry a scoped stop. Never kill every game on the machine.
                stopProfile()
            } else if let pid = foreignPid {
                if Self.gamePids().contains(pid) { kill(pid, SIGKILL) }
            } else {
                stopProfile()
            }
        }
    }

    // MARK: stop

    func stop() {
        guard busy, phase != .stopping else { return }
        presentation = nil
        shaderStatus = nil
        phase = .stopping
        stopAsked = Date()
        stopProfile()
    }

    private static func multiplayerActive() -> Bool {
        let file = Places.home.appendingPathComponent("Library/Application Support/Ethanol/VI-MP/active.lock")
        let fd = Darwin.open(file.path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
        guard fd >= 0 else { return false }
        defer { Darwin.close(fd) }
        return flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK
    }

    private func stopProfile() {
        if metalRun {
            guard let activeRoot else { return }
            let target = activeRoot.appendingPathComponent("target")
            let stop = Process()
            stop.executableURL = target.appendingPathComponent("wine-cx/bin/wineserver")
            stop.arguments = ["-k"]
            stop.environment = ClientPrivacy.childEnvironment().merging([
                "WINEPREFIX": MetalStory.profile(root: activeRoot, online: communityRun).path, "WINEMSYNC": "1"
            ]) { $1 }
            try? stop.run()
            // The Online helper stops its own prewarmer and closes the Mac menu host.
            if let process, process.isRunning { process.terminate() }
            return
        }
        let runner = Portable.runtime.appendingPathComponent("free-wine/wswine.bundle/bin/wine").path
        let prefix = (communityRun ? Portable.mp : Portable.runtime).appendingPathComponent("free-prefix").path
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
        if let new = tail?.more() { stats.add(new) }
        let asked = stopAsked != nil
        timer?.invalidate(); timer = nil
        if let a = activity { ProcessInfo.processInfo.endActivity(a) }
        presentation = nil
        shaderStatus = nil
        latestReading = nil
        storyInputs = nil
        activeRoot = nil
        activity = nil; process = nil; foreignPid = nil; tail = nil; stopAsked = nil; since = nil
        if let s = stats.summary { last = s; if !runKey.isEmpty { played?(runKey, s) } }
        runKey = ""
        phase = asked || code == 0 ? .ready : .failed(reason(code))
    }

    private func reason(_ code: Int32) -> String {
        let out = (try? String(contentsOf: output, encoding: .utf8)) ?? ""
        return ClientPrivacy.launchError(out, code: code, multiplayer: communityRun)
    }

    // MARK: looking things up

    private func field(_ name: String) -> String? {
        guard let f = try? FileHandle(forReadingFrom: output), let d = try? f.read(upToCount: 16384) else { return nil }
        for l in String(decoding: d, as: UTF8.self).split(separator: "\n") { if let r = l.range(of: name) { return String(l[r.upperBound...]) } }
        return nil
    }

    private func logs() -> [URL] {
        let all = (try? FileManager.default.contentsOfDirectory(at: Places.logs, includingPropertiesForKeys: nil)) ?? []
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
        runningGames().filter { $0.root == nil }.map { $0.pid }
    }

    private static func runningGames() -> [(pid: pid_t, root: URL?)] {
        let p = Process(), pipe = Pipe()
        p.executableURL = URL(fileURLWithPath: "/bin/ps")
        p.arguments = ["-ww", "-axo", "pid=,comm="]
        p.environment = ClientPrivacy.childEnvironment()
        p.standardOutput = pipe
        guard (try? p.run()) != nil else { return [] }
        let d = pipe.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        let roots = Portable.enabled ? [MetalStory.location(toolkit3: true), MetalStory.location(toolkit3: false)] : []
        return String(decoding: d, as: UTF8.self).split(separator: "\n").compactMap { line in
            let fields = line.split(separator: " ", maxSplits: 1)
            guard fields.count == 2, let pid = pid_t(fields[0]) else { return nil }
            let name = fields[1].trimmingCharacters(in: .whitespaces)
            if name.lowercased().hasSuffix("\\vodka.exe") { return (pid, nil) }
            guard name.hasSuffix("/winmac.exe") else { return nil }
            for root in roots where name == root.appendingPathComponent("target/engine/x86_64-pc-windows-gnullvm/release/winmac.exe").path {
                return (pid, root)
            }
            return nil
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
