import AppKit
import SwiftUI
import UniformTypeIdentifiers

/// The client can browse a folder without any engine or Windows dependencies.
/// In this edition, only code in this signed bundle can supply the engine.
enum Portable {
    static let enabled = (Bundle.main.object(forInfoDictionaryKey: "EthanolPortable") as? NSNumber)?.boolValue == true
    static let assets = Bundle.main.resourceURL!
    static let home = FileManager.default.homeDirectoryForCurrentUser
    static let support = home.appendingPathComponent("Library/Application Support/Ethanol Integrated")
    static let root = support.appendingPathComponent("Library")
    static let logs = home.appendingPathComponent("Library/Logs/Ethanol Integrated")
    static let menu = root.appendingPathComponent("Story/Menu-2802")
    static let faster = support.appendingPathComponent("FasterMP")
    static var fasterFiles: Bool {
        ["sixm.dll", "sixm_host.dll"].allSatisfy { nonempty(faster.appendingPathComponent("Client/" + $0)) }
    }
    static let runtime = root.appendingPathComponent("Runtime-3")
    static let engine = assets.appendingPathComponent("Engine")
    static let python = findPython()
    static var hasPython: Bool { fm.isExecutableFile(atPath: python.path) }
    private static func findPython() -> URL {
        let bundled = assets.appendingPathComponent("Python/bin/python3.12")
        if FileManager.default.isExecutableFile(atPath: bundled.path) { return bundled }
        let versions = ["3.14", "3.13", "3.12"]
        let candidates = versions.flatMap { v in [
            "/Library/Frameworks/Python.framework/Versions/\(v)/bin/python\(v)",
            "/opt/homebrew/bin/python\(v)",
            "/opt/homebrew/opt/python@\(v)/bin/python\(v)"
        ] }
        return URL(fileURLWithPath: candidates.first { FileManager.default.isExecutableFile(atPath: $0) }
                   ?? candidates[0])
    }
    static let engineFiles = ["run_with_eb_shim.sh", "kit/macos/common_m5.sh",
        "build/d3d12_eb_shim.dll", "build/vodka_eb_launch.exe",
        "ethanol/runtime/vodka.exe", "ethanol/runtime/bindings.ini",
        "ethanol/menu/mods/EthanolMenu.asi", "ethanol/menu/mods/ViceHook.dll", "ethanol/menu/mods/emotes.bin",
        "ethanol/runtime/fsr/amd_fidelityfx_loader_dx12.dll", "ethanol/native/ethanol_boost.dylib",
        "ethanol/native/ethanol_sound.dylib", "ethanol/native/ethanol_window.dylib"]
    static func engineProblem(_ folder: URL) -> String? {
        for name in engineFiles where !nonempty(folder.appendingPathComponent(name)) {
            return "Missing " + name + ". Reinstall Ethanol."
        }
        let shaders = folder.appendingPathComponent("ethanol/runtime/shader-replace")
        guard let files = try? fm.contentsOfDirectory(atPath: shaders.path), !files.isEmpty else {
            return "Reinstall Ethanol to restore the missing shaders."
        }
        return nil
    }
    static var hasEngine: Bool {
        engineProblem(engine) == nil
    }
    static let mp = support.appendingPathComponent("VI-MP")
    static let exeName = "game_scarlett_master.exe"
    static let required = ["common.rpf", "data.rpf", "audio.rpf", "levels.rpf", "shaders.rpf", "textures.rpf", "script.rpf"]
    static let fm = FileManager.default
    static func nonempty(_ url: URL) -> Bool {
        guard let v = try? url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey]) else { return false }
        return v.isRegularFile == true && (v.fileSize ?? 0) > 0 && fm.isReadableFile(atPath: url.path)
    }
    static func executable(_ url: URL) -> Bool {
        guard url.lastPathComponent.lowercased() == exeName, nonempty(url), let file = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? file.close() }
        return (try? file.read(upToCount: 2)) == Data([77, 90])
    }
    static func archives(_ dir: URL) -> Bool {
        guard let files = try? fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else { return false }
        return files.contains { $0.pathExtension.lowercased() == "rpf" && nonempty($0) }
    }
    static func resolve(_ dir: URL) -> URL? {
        [dir, dir.appendingPathComponent("App")].first(where: archives)
    }
    static func missing(_ dir: URL) -> [String] {
        required.filter { !nonempty(dir.appendingPathComponent($0)) }
    }
    static func saved(_ key: String) -> URL? {
        guard let path = UserDefaults.standard.string(forKey: key), path.hasPrefix("/") else { return nil }
        return URL(fileURLWithPath: path)
    }
    static var directory: URL? { saved("gameFolder") }
    static var file: URL? { saved("gameFile") }
    static var canBrowse: Bool { directory.map(archives) == true }
    static var hasGame: Bool {
        guard let directory, let file else { return false }
        return executable(file) && missing(directory).isEmpty
    }
    static var hasRuntime: Bool {
        fm.isExecutableFile(atPath: runtime.appendingPathComponent("free-wine/wswine.bundle/bin/wine").path) &&
        ["free-prefix/system.reg", "free-prefix/drive_c/windows/system32/d3dcompiler_47.dll",
         "free-wine/wswine.bundle/lib/external/libd3dshared.dylib"].allSatisfy { nonempty(runtime.appendingPathComponent($0)) }
    }
    static var onlineFiles: Bool {
        CommunityBuild.allCases.allSatisfy { $0.available(in: mp) } &&
        fm.isExecutableFile(atPath: mp.appendingPathComponent("0.4.0/nui-local/vimp-nui-host").path)
    }
    static var ready: Bool { hasPython && hasGame && hasRuntime && hasEngine }
    static var hasOnlineProfile: Bool { nonempty(mp.appendingPathComponent("free-prefix/system.reg")) }
    static var onlineReady: Bool { ready && onlineFiles && hasOnlineProfile }

    static func environment() -> [String:String] {
        var env = ["ETHANOL_PORTABLE_HOME": root.path, "ETHANOL_PYTHON": python.path,
                   "GTA6_M5_KIT": engine.appendingPathComponent("kit").path,
                   "GTA6_FREE_WINE_DIR": runtime.appendingPathComponent("free-wine").path,
                   "GTA6_FREE_PREFIX": runtime.appendingPathComponent("free-prefix").path,
                   "GTA6_M5_STATE": root.appendingPathComponent("Story").path,
                   "GTA6_M5_LOGS": logs.appendingPathComponent("Story").path,
                   "ETHANOL_MENU": menu.path]
        if let directory { env["ETHANOL_GAME_DIR"] = directory.path }
        if let file { env["ETHANOL_SCARLETT_EXE"] = file.path }
        return env
    }
    static func publish() {
        if directory == nil { unsetenv("ETHANOL_GAME_DIR") }
        if file == nil { unsetenv("ETHANOL_SCARLETT_EXE") }
        for (key,value) in environment() { setenv(key, value, 1) }
    }
    // The renderer runs in place. Only the Story menu needs a writable location
    // for the process rendezvous and its log. Never give either to Online.
    static func prepareEngine(storyMenu: Bool = false) throws {
        guard hasEngine else { throw CocoaError(.fileNoSuchFile) }
        guard storyMenu else { return }
        let source = engine.appendingPathComponent("ethanol/menu/mods")
        try fm.createDirectory(at: menu.deletingLastPathComponent(), withIntermediateDirectories: true)
        guard menu.resolvingSymlinksInPath().path == menu.path else { throw CocoaError(.fileReadNoPermission) }
        if !fm.fileExists(atPath: menu.path) {
            let temporary = menu.deletingLastPathComponent().appendingPathComponent(UUID().uuidString)
            try fm.copyItem(at: source, to: temporary)
            try fm.moveItem(at: temporary, to: menu)
        }
        let plugins = try fm.contentsOfDirectory(at: menu, includingPropertiesForKeys: nil)
            .filter { ["asi", "dll"].contains($0.pathExtension.lowercased()) }
        guard Set(plugins.map(\.lastPathComponent)) == ["EthanolMenu.asi", "ViceHook.dll"],
              plugins.allSatisfy({ $0.resolvingSymlinksInPath().path == $0.path &&
                  fm.contentsEqual(atPath: $0.path, andPath: source.appendingPathComponent($0.lastPathComponent).path) })
        else { throw CocoaError(.fileReadCorruptFile) }
    }
    static func storyOptions(_ options: [String]) -> [String] {
        let safe = options == ["--safe-profile"]
        let normal = options.filter { !["--native-lit", "--ethanol", "--mods"].contains($0) }
        var result = ["--ethanol", "--lit", "--smooth", "--no-hud", "--sun-pack", "--fsr", "--fps", "30"]
        result += safe ? ["--windowed", "--res", "1280x720", "--scale", "0.67", "--no-fg"] : normal
        if let file { result.append(file.path) }
        return result
    }
}

enum SetupMode: String, CaseIterable {
    case story = "Story", online = "Online", files = "Files"
    var symbol: String {
        switch self { case .story: return "play.fill"; case .online: return "globe"; case .files: return "folder.fill" }
    }
}

/// Validate the entire selection before changing either saved path.
struct GameSelection {
    let folder: URL
    let executable: URL?

    init?(pair urls: [URL]) {
        guard urls.count == 2, urls.allSatisfy({ $0.isFileURL }),
              let file = urls.first(where: Portable.executable),
              let directory = urls.first(where: { $0 != file }),
              let resolved = Portable.resolve(directory) else { return nil }
        folder = resolved
        executable = file
    }

    init?(folder url: URL, previousFolder: URL?, previousFile: URL?) {
        guard let resolved = Portable.resolve(url) else { return nil }
        folder = resolved
        // Respect an explicit choice, including Scarlett dropped before the folder.
        // Changing installations must never silently carry the old executable over.
        if previousFolder == nil || previousFolder?.standardizedFileURL.path == resolved.standardizedFileURL.path,
           let previousFile, Portable.executable(previousFile) {
            executable = previousFile
        } else {
            let adjacent = resolved.appendingPathComponent(Portable.exeName)
            executable = Portable.executable(adjacent) ? adjacent : nil
        }
    }

    func save(to preferences: UserDefaults) {
        preferences.set(folder.path, forKey: "gameFolder")
        preferences.set(executable?.path, forKey: "gameFile")
    }
}

enum SetupStep: String, CaseIterable {
    case python = "Python", folder = "Game folder", exe = "Scarlett", engine = "Built-in engine"
    case runtime = "Runtime", clients = "Online", finish = "Ready"
}

struct SetupState {
    var python = false, folder = false, complete = false, exe = false, engine = false
    var runtime = false, profile = false, clients = false
    func steps(_ mode: SetupMode) -> [SetupStep] {
        var list: [SetupStep] = python ? [] : [.python]
        list.append(.folder)
        if mode != .files { list += [.exe, .engine, .runtime] }
        if mode == .online { list.append(.clients) }
        return list
    }
    func done(_ item: SetupStep, _ mode: SetupMode) -> Bool {
        switch item {
        case .python: return python
        case .folder: return folder && (mode == .files || complete)
        case .exe: return exe
        case .engine: return engine
        case .runtime: return runtime && (mode != .online || profile)
        case .clients: return clients
        case .finish: return next(mode) == .finish
        }
    }
    func next(_ mode: SetupMode) -> SetupStep {
        steps(mode).first { !done($0, mode) } ?? .finish
    }
}

@MainActor
final class SetupController: NSObject, ObservableObject, NSWindowDelegate {
    private var window: NSWindow?
    var presented: Bool { window != nil }
    @Published private(set) var mode: SetupMode = .story
    @Published private(set) var step: SetupStep = .folder
    @Published private(set) var state = SetupState()
    @Published var dmg: URL?
    @Published var message = ""
    @Published var active = false
    @Published var agreed = false
    @Published var waiting = false
    @Published var dragging = false
    private var process: Process?
    private var observer: Timer?
    private var picture: Bool { CommandLine.arguments.contains("--setup-picture") }
    var folder: URL? { Portable.directory }
    var game: URL? { Portable.file }
    var missing: [String] = []

    func refresh() {
        let browse = Portable.canBrowse
        missing = folder.map(Portable.missing) ?? Portable.required
        let runtime = Portable.hasRuntime
        state = SetupState(python: Portable.hasPython, folder: browse, complete: missing.isEmpty,
                           exe: game.map(Portable.executable) == true, engine: Portable.hasEngine,
                           runtime: runtime, profile: Portable.hasOnlineProfile, clients: Portable.onlineFiles)
        (NSApp.delegate as? AppDelegate)?.game.refreshSetup()
    }
    func setMode(_ choice: SetupMode) {
        guard !active else { return }
        mode = choice
        if !picture { UserDefaults.standard.set(mode.rawValue, forKey: "setupMode") }
        advance()
    }
    func advance() {
        refresh()
        selectStep(state.next(mode))
    }
    func selectStep(_ item: SetupStep) {
        guard !active else { return }
        message = ""
        stopWatching()
        step = item
        if item == .runtime && !state.runtime && !picture && dmg == nil { detect() }
    }

    func show(white: Bool, forOnline: Bool = false, filesOnly: Bool = false, resume: Bool = false) {
        if active { window?.makeKeyAndOrderFront(nil); return }
        let last = UserDefaults.standard.string(forKey: "setupMode").flatMap(SetupMode.init(rawValue:))
        let choice: SetupMode = filesOnly ? .files : forOnline ? .online : resume ? (last ?? .story) : .story
        setMode(choice)
        if let window { window.makeKeyAndOrderFront(nil); return }
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 660, height: 548),
                         styleMask: [.titled, .closable, .miniaturizable, .fullSizeContentView], backing: .buffered, defer: false)
        w.title = "Ethanol Setup"
        w.titleVisibility = .hidden
        w.titlebarAppearsTransparent = true
        w.isReleasedWhenClosed = false
        w.appearance = NSAppearance(named: white ? .aqua : .darkAqua)
        w.delegate = self
        let host = Host(rootView: SetupView(model: self).environment(\.look, Look(white: white)))
        host.sizingOptions = []
        w.contentView = host
        self.window = w
        w.center()
        w.makeKeyAndOrderFront(nil)
        if picture {
            DispatchQueue.main.asyncAfter(deadline: .now()+0.5) {
                guard let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds) else { exit(2) }
                host.cacheDisplay(in: host.bounds, to: rep)
                do { try rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: "setup.png")); exit(0) }
                catch { exit(2) }
            }
        }
    }
    func windowWillClose(_ n: Notification) {
        stopWatching()
        window = nil
        agreed = false
        if !picture { UserDefaults.standard.set(true, forKey: "dismissedWelcome") }
        guard let app = NSApp.delegate as? AppDelegate else { return }
        app.game.refreshSetup()
        app.window.makeKeyAndOrderFront(nil)
    }
    func windowShouldClose(_ sender: NSWindow) -> Bool { !active }
    func finish(_ destination: SetupMode? = nil) {
        guard !active, let app = NSApp.delegate as? AppDelegate else { return }
        if let destination {
            refresh()
            guard state.next(destination) == .finish else { setMode(destination); return }
        }
        window?.close()
        if destination == .files { app.openFiles() }
        if destination == .online { app.openOnline() }
    }
    func choose(_ kind: SetupStep) {
        guard !active else { return }
        let panel = NSOpenPanel()
        panel.canChooseDirectories = kind == .folder
        panel.canChooseFiles = kind != .folder
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        switch kind {
        case .folder:
            panel.message = "Choose the folder with your RPF files or its parent."
            panel.directoryURL = folder
        case .exe:
            panel.message = "Choose your game_scarlett_master.exe file."
            panel.directoryURL = folder
        case .runtime:
            panel.message = "Choose Apple’s Game Porting Toolkit 3.0 disk image."
            panel.directoryURL = Portable.home.appendingPathComponent("Downloads")
        default: return
        }
        guard let w = window else { return }
        panel.beginSheetModal(for: w) { [weak self] response in
            if response == .OK, let url = panel.url { self?.attach(url, as: kind) }
        }
    }

    func dropped(_ providers: [NSItemProvider]) -> Bool {
        guard !active, let window, !providers.isEmpty else { return false }
        let count = providers.count
        guard count == 1 || (count == 2 && mode != .files) else {
            message = mode == .files ? "Drop one game folder or RPF file." : "Drop just your game folder and Scarlett together."
            return false
        }
        var urls = [URL]()
        let receive: @MainActor @Sendable (URL?) -> Void = { [weak self, weak window, mode, step] url in
            guard let self, let window, self.window === window, !self.active,
                  self.mode == mode, self.step == step else { return }
            guard let url, url.isFileURL else { self.message = "Drop a local file or folder from Finder."; return }
            urls.append(url)
            guard urls.count == count else { return }
            if count == 2 {
                guard let pair = GameSelection(pair: urls) else {
                    self.message = "Drop a folder with RPF archives and a readable game_scarlett_master.exe together."
                    return
                }
                pair.save(to: .standard)
                Portable.publish()
                self.advance()
                return
            }
            let ext = url.pathExtension.lowercased()
            if ext == "rpf" { self.attach(url.deletingLastPathComponent(), as: .folder) }
            else if mode == .files { self.attach(url, as: .folder) }
            else if ext == "exe" { self.attach(url, as: .exe) }
            else if ext == "dmg" {
                self.selectStep(.runtime)
                self.attach(url, as: .runtime)
            }
            else { self.attach(url, as: .folder) }
        }
        for provider in providers {
            provider.loadDataRepresentation(forTypeIdentifier: UTType.fileURL.identifier) { data, _ in
                let url = data.flatMap { URL(dataRepresentation: $0, relativeTo: nil) }
                DispatchQueue.main.async { receive(url) }
            }
        }
        return true
    }
    func attach(_ url: URL, as kind: SetupStep) {
        guard !active else { return }
        message = ""
        let prefs = UserDefaults.standard
        switch kind {
        case .runtime:
            guard url.pathExtension.lowercased() == "dmg", Portable.nonempty(url) else {
                message = "Choose an Apple disk image (.dmg)."; return
            }
            stopWatching()
            dmg = url
            return
        case .folder:
            guard let selection = GameSelection(folder: url, previousFolder: folder, previousFile: game) else {
                message = "No readable RPF archives here. Choose the extracted App folder."; return
            }
            selection.save(to: prefs)
        case .exe:
            guard Portable.executable(url) else { message = "Choose a readable game_scarlett_master.exe file."; return }
            prefs.set(url.path, forKey: "gameFile")
            let parent = url.deletingLastPathComponent()
            if !Portable.canBrowse && Portable.archives(parent) { prefs.set(parent.path, forKey: "gameFolder") }
        default: return
        }
        Portable.publish()
        advance()
    }

    private func detect() {
        let downloads = Portable.fm.urls(for: .downloadsDirectory, in: .userDomainMask).first
            ?? Portable.home.appendingPathComponent("Downloads")
        for name in ["Game_Porting_Toolkit_3.0.dmg", "Game Porting Toolkit 3.0.dmg",
                     "Evaluation environment for Windows games 3.0.dmg", "Evaluation_environment_for_Windows_games_3.0.dmg"] {
            let image = downloads.appendingPathComponent(name)
            if Portable.nonempty(image) {
                dmg = image
                stopWatching()
                return
            }
        }
    }
    private func stopWatching() { observer?.invalidate(); observer = nil; waiting = false }
    func getApple() {
        NSWorkspace.shared.open(URL(string: "https://developer.apple.com/download/all/?q=Game%20Porting%20Toolkit%203.0")!)
        stopWatching()
        waiting = true
        observer = Timer.scheduledTimer(withTimeInterval: 3, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.detect() }
        }
        message = "Download version 3.0 to Downloads. Ethanol will find it here."
    }
    func install() {
        guard let dmg, agreed, !active else { return }
        stopWatching()
        run("runtime_setup", ["--dest", Portable.runtime.path, "--dmg", dmg.path,
                             "--online-prefix", Portable.mp.appendingPathComponent("free-prefix").path, "--sdk-license-accepted"])
    }
    func installOnline() {
        run("install_online", ["--dest", Portable.mp.path])
    }
    private func run(_ script: String, _ arguments: [String]) {
        guard !active, (NSApp.delegate as? AppDelegate)?.game.busy != true else {
            message = "Close the game before installing."; return
        }
        let job = Process(), pipe = Pipe()
        job.executableURL = Portable.python
        job.environment = ClientPrivacy.childEnvironment()
        job.arguments = ["-IBu", Portable.assets.appendingPathComponent(script+".py").path] + arguments
        job.standardInput = FileHandle.nullDevice
        job.standardOutput = pipe
        job.standardError = pipe
        active = true
        process = job
        message = "Checking the download…"
        do { try job.run() } catch {
            process = nil; active = false; message = "Setup couldn’t start. Check your Python installation."; return
        }
        DispatchQueue.global(qos: .utility).async { [weak self] in
            var tail = Data(), last = ""
            while true {
                let part = pipe.fileHandleForReading.availableData
                if part.isEmpty { break }
                tail.append(part)
                while let i = tail.firstIndex(of: 10) {
                    let line = String(decoding: tail[..<i], as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
                    tail.removeSubrange(...i)
                    if !line.isEmpty {
                        last = line
                        DispatchQueue.main.async { [weak self] in self?.message = line }
                    }
                }
            }
            job.waitUntilExit()
            let success = job.terminationStatus == 0
            let status = success ? (script == "runtime_setup" ? "Mac runtime installed." : "Online clients verified.") : last.isEmpty ? "Installation stopped. Try again." : last
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.message = status
                self.process = nil
                self.refresh()
                self.active = false
                if success { self.advance() }
            }
        }
    }
}
