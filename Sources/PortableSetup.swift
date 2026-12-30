import AppKit
import SwiftUI

/// The client can browse a folder without any engine or Windows dependencies.
/// Only an engine explicitly selected by the user may be launched.
enum Portable {
    static let enabled = (Bundle.main.object(forInfoDictionaryKey: "EthanolPortable") as? NSNumber)?.boolValue == true
    static let assets = Bundle.main.resourceURL!
    static let home = FileManager.default.homeDirectoryForCurrentUser
    static let root = home.appendingPathComponent("Library/Application Support/Ethanol/Library")
    static let runtime = root.appendingPathComponent("Runtime-3")
    static var engine: URL {
        saved("clientEngine") ?? root.appendingPathComponent("Engine")
    }
    static let python = findPython()
    static var hasPython: Bool { fm.isExecutableFile(atPath: python.path) }
    private static func findPython() -> URL {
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
        "ethanol/runtime/vodka.exe", "ethanol/native/ethanol_boost.dylib",
        "ethanol/native/ethanol_sound.dylib", "ethanol/native/ethanol_window.dylib"]
    static func engineProblem(_ folder: URL) -> String? {
        for name in engineFiles where !nonempty(folder.appendingPathComponent(name)) {
            return "Missing " + name + ". Choose a complete portable Engine folder."
        }
        let shaders = folder.appendingPathComponent("ethanol/runtime/shader-replace")
        guard let files = try? fm.contentsOfDirectory(atPath: shaders.path), !files.isEmpty else {
            return "Choose the portable Engine folder with its shader replacements."
        }
        guard fm.isWritableFile(atPath: folder.path) else { return "Choose a writable copy of your Engine folder." }
        return nil
    }
    static var hasEngine: Bool {
        guard let selected = saved("clientEngine") else { return false }
        return engineProblem(selected) == nil
    }
    static let mp = home.appendingPathComponent("Library/Application Support/Ethanol/VI-MP")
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
                   "GTA6_M5_LOGS": home.appendingPathComponent("Library/Logs/Ethanol/Story").path]
        if let directory { env["ETHANOL_GAME_DIR"] = directory.path }
        if let file { env["ETHANOL_SCARLETT_EXE"] = file.path }
        return env
    }
    static func publish() {
        if directory == nil { unsetenv("ETHANOL_GAME_DIR") }
        if file == nil { unsetenv("ETHANOL_SCARLETT_EXE") }
        for (key,value) in environment() { setenv(key, value, 1) }
    }
    static func prepareEngine() throws {
        guard hasEngine else { throw CocoaError(.fileNoSuchFile) }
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

@MainActor
final class SetupController: NSObject, ObservableObject, NSWindowDelegate {
    private var window: NSWindow?
    @Published var folder = Portable.directory
    @Published var game = Portable.file
    @Published var engine = Portable.saved("clientEngine")
    @Published var dmg: URL?
    @Published var message = ""
    @Published var active = false
    @Published var online = Portable.onlineFiles
    @Published var installed = Portable.hasRuntime
    @Published var agreed = false
    @Published var waiting = false
    private var process: Process?
    private var observer: Timer?
    var ready: Bool { Portable.ready }

    @Published private(set) var wantsOnline = false
    func show(white: Bool, forOnline: Bool = false) {
        wantsOnline = forOnline
        let reason = forOnline ? "Connect your game and engine, install the runtime and download Online." : ""
        if !active { message = reason; installed = Portable.hasRuntime; online = Portable.onlineFiles }
        if let window { window.makeKeyAndOrderFront(nil); return }
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 640, height: Portable.hasPython ? 662 : 698),
                         styleMask: [.titled, .closable, .fullSizeContentView], backing: .buffered, defer: false)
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
        if !installed && dmg == nil && !CommandLine.arguments.contains("--setup-picture") { detect() }
        if CommandLine.arguments.contains("--setup-picture") {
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
        (NSApp.delegate as? AppDelegate)?.game.refreshSetup()
    }
    func windowShouldClose(_ sender: NSWindow) -> Bool { !active }
    func finish(files: Bool = false) {
        guard !active, let app = NSApp.delegate as? AppDelegate else { return }
        window?.close()
        app.window.makeKeyAndOrderFront(nil)
        if files { app.openFiles() }
    }
    func select(_ kind: String) {
        guard !active else { return }
        let panel = NSOpenPanel()
        panel.canChooseDirectories = kind == "folder" || kind == "engine"
        panel.canChooseFiles = !panel.canChooseDirectories
        panel.allowsMultipleSelection = false
        panel.message = kind == "folder" ? "Choose the game folder containing the RPF files, or its parent." :
            kind == "engine" ? "Choose your trusted, writable Ethanol Engine folder. Play runs code from this folder." :
            kind == "exe" ? "Choose game_scarlett_master.exe." : "Choose the Game Porting Toolkit 3.0 disk image from Apple."
        if kind == "exe" { panel.directoryURL = folder }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        message = ""
        if kind == "engine" {
            if let problem = Portable.engineProblem(url) { message = problem; return }
            UserDefaults.standard.set(url.path, forKey: "clientEngine")
            engine = url
            Portable.publish()
            return
        }
        if kind == "dmg" {
            guard url.pathExtension.lowercased() == "dmg", Portable.nonempty(url) else { message = "Choose an Apple disk image (.dmg)."; return }
            stopWatching(); dmg = url
            return
        }
        if kind == "folder" {
            guard let found = Portable.resolve(url) else { message = "No readable RPF files here. Choose the extracted App folder."; return }
            folder = found
            let candidate = found.appendingPathComponent(Portable.exeName)
            if Portable.executable(candidate) { game = candidate }
            else if let game, Portable.archives(game.deletingLastPathComponent()) { self.game = nil }
        } else {
            guard Portable.executable(url) else { message = "Choose a readable game_scarlett_master.exe file."; return }
            game = url
            let parent = url.deletingLastPathComponent()
            if Portable.archives(parent) { folder = parent }
        }
        UserDefaults.standard.set(folder?.path, forKey: "gameFolder")
        UserDefaults.standard.set(game?.path, forKey: "gameFile")
        Portable.publish()
        if let folder {
            let missing = Portable.missing(folder)
            if !missing.isEmpty { message = "You can browse now. Play still needs " + missing.prefix(3).joined(separator: ", ") + (missing.count > 3 ? " and more." : ".") }
        }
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
                if agreed { install() }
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
                self.installed = Portable.hasRuntime
                self.online = Portable.onlineFiles
                self.active = false
            }
        }
    }
}

private struct SetupView: View {
    @ObservedObject var model: SetupController
    @Environment(\.look) private var look

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .bottom) {
                DotText(text: "ETHANOL", pitch: 5)
                Spacer()
                Caption(text: "Setup  /  Apple silicon")
            }
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Want help with setup?").font(.system(size: 14, weight: .semibold))
                    Text("Paste the prompt into an AI assistant that can use your Mac.")
                        .font(.system(size: 12)).foregroundStyle(look.ink.opacity(0.73))
                }
                Spacer()
                CopyPromptButton(inSetup: true) {
                    SetupPrompt.current(image: model.dmg, wantsOnline: model.wantsOnline)
                }
            }
            if !Portable.hasPython {
                HStack {
                    Text("Install Python 3.12–3.14, then reopen Ethanol.").font(.system(size: 13))
                    Spacer()
                    Link("Get Python ↗", destination: URL(string: "https://www.python.org/downloads/macos/")!).underline()
                }
            }
            VStack(spacing: 0) {
                row("01", "GTA VI folder", model.folder?.path ?? "Choose the folder with your .rpf files", model.folder == nil ? "Choose" : "Change", Portable.canBrowse) { model.select("folder") }
                Divider().overlay(look.ink.opacity(0.12))
                row("02", "Scarlett executable", model.game?.path ?? Portable.exeName, model.game == nil ? "Choose" : "Change", model.game.map(Portable.executable) == true) { model.select("exe") }
                Divider().overlay(look.ink.opacity(0.12))
                row("03", "Ethanol engine", model.engine?.path ?? "Separate Engine folder needed to play", model.engine == nil ? "Choose" : "Change", Portable.hasEngine) { model.select("engine") }
            }.background(look.ink.opacity(0.075), in: RoundedRectangle(cornerRadius: 18))
            VStack(alignment: .leading, spacing: 0) {
                row("04", "Mac runtime", model.installed ? "Wine 11  ·  D3DMetal 3.0" : model.dmg?.lastPathComponent ?? "Game Porting Toolkit 3.0 from Apple", model.installed ? "Installed" : model.dmg == nil ? "Get from Apple" : "Install", model.installed, disabled: !Portable.hasPython || model.installed || (model.dmg != nil && !model.agreed)) {
                    if model.dmg == nil { model.getApple() } else { model.install() }
                }
                if !model.installed {
                    HStack(spacing: 5) {
                        Toggle("I agree to the", isOn: $model.agreed).toggleStyle(.checkbox)
                        Link("Microsoft Windows SDK license", destination: URL(string: "https://aka.ms/WinSDKLicenseURL")!).underline()
                        Spacer()
                        Button("Choose DMG…") { model.select("dmg") }.buttonStyle(.plain).underline()
                    }.font(.system(size: 12)).padding(.horizontal, 17)
                    Text("Allow 3 GB for setup. Approve Rosetta and review Apple’s terms if prompted.")
                        .font(.system(size: 12)).foregroundStyle(look.ink.opacity(0.76))
                        .padding(.horizontal, 17).padding(.vertical, 11)
                }
            }.background(look.ink.opacity(0.075), in: RoundedRectangle(cornerRadius: 18))
            row("05", "Online  ·  Optional", model.online ? "VI:MP Stable and Beta installed" : "VI:MP Stable and Beta  ·  32 MB", model.online ? "Verify" : "Download", model.online, disabled: !Portable.hasPython) { model.installOnline() }
                .background(look.ink.opacity(0.075), in: RoundedRectangle(cornerRadius: 18))
            HStack(spacing: 9) {
                if model.active || model.waiting { ProgressView().controlSize(.small) }
                Text(model.message.isEmpty ? (model.ready ? "Ready to play." : !Portable.hasPython ? "Python is required for browsing and setup." : "You can browse as soon as the folder is connected.") : model.message)
                    .font(.system(size: 12, design: .monospaced)).fixedSize(horizontal: false, vertical: true)
                    .lineLimit(3).textSelection(.enabled).help(model.message)
            }
            Spacer(minLength: 0)
            HStack {
                Button("Browse files") { model.finish(files: true) }
                    .buttonStyle(.plain).disabled(!Portable.hasPython || !Portable.canBrowse).opacity(Portable.hasPython && Portable.canBrowse ? 1 : 0.4)
                Spacer()
                action(model.ready ? "Go to launcher" : "Finish later", disabled: false) { model.finish() }
            }
        }
        .padding(.horizontal, 28).padding(.bottom, 25).padding(.top, 42)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .disabled(model.active)
        .foregroundStyle(look.ink).background(look.paper).tint(look.ink).ignoresSafeArea()
    }

    private func action(_ label: String, disabled: Bool, _ onTap: @escaping () -> Void) -> some View {
        Button(action: onTap) {
            Text(label).font(.system(size: 12, weight: .semibold, design: .monospaced))
                .fixedSize().padding(.horizontal, 16).frame(height: 32)
                .foregroundStyle(look.paper).background(look.ink, in: Capsule())
        }.buttonStyle(Press()).disabled(disabled).opacity(disabled ? 0.52 : 1)
    }
    private func row(_ n: String, _ label: String, _ detail: String, _ button: String, _ done: Bool,
                     disabled: Bool = false, onTap: @escaping () -> Void) -> some View {
        HStack(spacing: 13) {
            Group {
                if done { Image(systemName: "checkmark.circle.fill").font(.system(size: 17)) }
                else { Text(n).font(.system(size: 12, weight: .medium, design: .monospaced)).opacity(0.65) }
            }.frame(width: 22)
            VStack(alignment: .leading, spacing: 4) {
                Text(label).font(.system(size: 14, weight: .semibold))
                Text(verbatim: detail).font(.system(size: 12, design: .monospaced))
                    .opacity(0.72).lineLimit(1).truncationMode(.middle).help(detail)
            }
            Spacer(minLength: 0)
            action(button, disabled: disabled, onTap)
        }.padding(.horizontal, 16).frame(height: 65)
    }
}
