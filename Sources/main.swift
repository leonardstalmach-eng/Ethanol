import AppKit
import SwiftUI

// Starting point of the app: the window, the menu bar, and the command line switches for working on it without a window:
//   Ethanol --check            tries presets and settings in a temporary folder (Checks.swift)
//   Ethanol --pictures FOLDER  draws every state of the window and the in-game menu as PNG (Pictures.swift)
//   Ethanol --icon FILE        draws the app icon (used by build.sh)

/// Its buttons work with the first click, also while the game is in front.
final class Host<V: View>: NSHostingView<V> { override func acceptsFirstMouse(for e: NSEvent?) -> Bool { true } }

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate, NSMenuItemValidation {
    let game = Game(live: !filePlayerTest), choices = Choices(), matrix = Matrix()
    var window: NSWindow!
    private(set) lazy var over = MenuPanel(game: game, choices: choices)
    private lazy var fpsPanel = FPSPanel(game: game, choices: choices)
    private var ends: Any?, theme: Any?
    @MainActor private lazy var servers = CommunityServers()
    @MainActor private lazy var setup = SetupController()
    @objc func openSetup() { MainActor.assumeIsolated {
        guard Portable.enabled, !game.busy || CommandLine.arguments.contains("--setup-picture") else { return }
        setup.show(white: choices.white)
    } }
    @objc func openVISetup() { MainActor.assumeIsolated {
        guard !game.busy else { return }
        setup.show(white: choices.white, forOnline: true)
    } }
    @objc func openOnline() { MainActor.assumeIsolated {
        servers.show(white: choices.white)
    } }
    @objc func openFaster() { MainActor.assumeIsolated {
        servers.show(white: choices.white, faster: true)
    } }
    private var files: StudioWindow?
    private var testCycles = 0
    private var testing: Bool { CommandLine.arguments.contains("--files-smoke-test") }

    @objc func openFiles() {
        if let files { files.reveal(); return }
        if Portable.enabled {
            guard testing || (Portable.hasPython && Portable.canBrowse) else {
                MainActor.assumeIsolated { setup.show(white: choices.white, filesOnly: true) }
                return
            }
            Portable.publish()
        }
        let viewer = StudioWindow()
        files = viewer
        viewer.present(white: choices.white) { [weak self] in
            guard let self else { return }
            self.files = nil
            NSApp.windowsMenu = nil
            self.menu()
            self.window.makeKeyAndOrderFront(nil)
            if self.testing {
                self.testCycles += 1
                guard self.window.isVisible, self.window.contentView is Host<Main> else { exit(1) }
                if self.testCycles == 1 {
                    DispatchQueue.main.async { self.openFiles() }
                } else {
                    print("Ethanol launcher to files and back twice PASS")
                    NSApp.terminate(nil)
                }
            }
        }
        window.orderOut(nil)
        matrix.visible = false
    }

    private var picking = false
    @MainActor func presentLivePicker(_ active: ReplayMonitor, automatic: Bool) {
        guard !picking, NSApp.modalWindow == nil, game.liveReplay === active else { return }
        let renderer = game.rendererLog.flatMap { OnlinePresentation.owner(of: $0) }
        let front = NSWorkspace.shared.frontmostApplication?.processIdentifier
        if automatic && !NSApp.isActive && (renderer == nil || front != renderer) {
            active.didPresent() // Leave a notice rather than pulling focus from another app.
            return
        }
        active.didPresent()
        picking = true
        defer { picking = false }
        NSApp.activate(ignoringOtherApps: true)
        let session = active.id
        let check = Timer(timeInterval: 0.5, repeats: true) { @MainActor [weak self] _ in
            guard let self, self.picking, NSApp.modalWindow != nil else { return }
            if self.game.liveReplay?.id != session { NSApp.abortModal() }
        }
        RunLoop.main.add(check, forMode: .common)
        let result = ReplayPicker.choose(current: active.selection)
        check.invalidate()
        active.didPresent()
        guard game.liveReplay === active else { return }
        if let result, !game.switchTo(result, from: active) {
            let alert = NSAlert()
            alert.messageText = "Couldn’t switch missions"
            alert.informativeText = "Your game is still open. Wait for the current load to finish, then choose Missions again."
            alert.runModal()
            return
        }
        if let pid = renderer, let log = game.rendererLog, OnlinePresentation.owner(of: log) == pid,
           let target = NSRunningApplication(processIdentifier: pid) {
            target.unhide()
            target.activate(options: [])
        }
    }

    @objc func openMissions() {
        MainActor.assumeIsolated {
            guard Portable.enabled, !filePlayerTest, !picking, NSApp.modalWindow == nil else { return }
            if let active = game.liveReplay { presentLivePicker(active, automatic: false); return }
            game.look()
            guard !game.busy else {
                let alert = NSAlert()
                alert.messageText = "A game is running"
                alert.informativeText = game.openingRun && game.replayNotice != nil
                    ? "The checkpoint is still loading. Missions becomes available when the game confirms it."
                    : "Quit this session to start an isolated replay. You can then switch between replays without closing the game."
                alert.runModal()
                return
            }
            guard Portable.ready else { openSetup(); return }
            guard let selection = ReplayPicker.choose() else { return }
            game.look()
            guard !game.busy else { return }
            if selection == "opening" { startPrologue(); return }
            guard Game.hasReplaySave else {
                let alert = NSAlert()
                alert.messageText = "Replay needs a Story save"
                alert.informativeText = "Play Story until you have a free-roam save. You can also choose Fresh prologue to start the opening without a save."
                alert.runModal()
                return
            }
            files?.returnForMission()
            window.makeKeyAndOrderFront(nil)
            game.start(choices.options, opening: true, checkpoint: selection)
        }
    }

    @objc func openPrologue() {
        guard Portable.enabled, !filePlayerTest else { return }
        game.look()
        let dialog = NSAlert()
        if game.busy {
            dialog.messageText = "A game is already running"
            dialog.informativeText = "Finish your current session before starting the prologue. Ethanol will leave your game open."
            dialog.runModal()
            return
        }
        dialog.messageText = "Play the opening mission?"
        dialog.informativeText = "Start the prologue in the game engine. Select your player if prompted. The game continues after the cinematic. Quit when you’re done. Each replay uses separate saves, with Story mods and Online disabled."
        dialog.addButton(withTitle: "Play prologue")
        dialog.addButton(withTitle: "Cancel")
        guard dialog.runModal() == .alertFirstButtonReturn else { return }
        startPrologue()
    }
    private func startPrologue() {
        guard !game.busy, Portable.enabled, !filePlayerTest else { return }
        files?.returnForMission()
        window.makeKeyAndOrderFront(nil)
        if !Portable.ready { openSetup(); return }
        game.start(choices.options, opening: true)
    }

    @objc func suspendStory() { game.toggleSuspend() }

    func validateMenuItem(_ item: NSMenuItem) -> Bool {
        guard item.action == #selector(suspendStory) else { return true }
        item.title = game.suspended ? "Resume Story" : "Suspend Story"
        return game.suspended || game.canSuspend
    }

    func applicationDockMenu(_ sender: NSApplication) -> NSMenu? {
        guard game.phase == .running, !game.communityRun else { return nil }
        let menu = NSMenu()
        menu.autoenablesItems = false
        if game.openingRun {
            guard game.liveReplay != nil else { return nil }
            let change = menu.addItem(withTitle: "Switch mission…", action: #selector(openMissions), keyEquivalent: "")
            change.target = self
            return menu
        }
        let item = menu.addItem(withTitle: game.suspended ? "Resume Story" : "Suspend Story",
                                action: #selector(suspendStory), keyEquivalent: "")
        item.target = self
        item.isEnabled = game.suspended || game.canSuspend
        return menu
    }


    @objc func showGame() {
        if game.suspended { game.toggleSuspend(); return }
        guard game.busy, let pid = Game.gamePids().first else { return }
        let gameApp = NSRunningApplication(processIdentifier: pid)
        _ = gameApp?.unhide()
        _ = gameApp?.activate(options: [])
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard game.busy else { return .terminateNow }
        let dialog = NSAlert()
        dialog.messageText = "Close the game and quit Ethanol?"
        dialog.informativeText = "Any unsaved progress may be lost."
        dialog.addButton(withTitle: "Keep playing")
        dialog.addButton(withTitle: "Close and quit")
        guard dialog.runModal() == .alertSecondButtonReturn else { return .terminateCancel }
        guard game.busy else { return .terminateNow }
        quitAfterGame = true
        game.stop()
        guard game.phase == .stopping else {
            quitAfterGame = false
            return .terminateCancel
        }
        return .terminateLater
    }
    private var quitAfterGame = false

    func applicationWillTerminate(_ notification: Notification) {
        game.wakeStory(show: false)
        files?.shutdown()
    }

    func applicationDidFinishLaunching(_ n: Notification) {
        menu()
        _ = over
        _ = fpsPanel
        game.played = { [choices] key, s in
            choices.reload()  // changed in the game meanwhile: then the speed belongs to neither setting
            if choices.key == key { choices.store.ran(key, fps: s.fps, minutes: s.minutes) }
        }
        // Closed during a game, the app stays only for the menu over it.
        ends = game.$phase.sink { [weak self] _ in DispatchQueue.main.async { if let self, self.quitAfterGame && !self.game.busy { NSApp.reply(toApplicationShouldTerminate: true); return }
            if let self, self.files == nil, !self.game.busy, !self.window.isVisible, !self.window.isMiniaturized, !self.setup.presented { NSApp.terminate(nil) } } }
        window = NSWindow(contentRect: NSRect(origin: .zero, size: Main.size), styleMask: [.titled, .closable, .miniaturizable, .fullSizeContentView], backing: .buffered, defer: false)
        window.title = "Ethanol Integrated · 2.4.4 (preview)"
        window.titleVisibility = .hidden
        window.titlebarAppearsTransparent = true
        window.isReleasedWhenClosed = false
        for b in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] { window.standardWindowButton(b)?.isHidden = true }
        // Text fields take some colours from the system, so it is told which look is on.
        theme = choices.$white.sink { [weak self] w in self?.window.appearance = NSAppearance(named: w ? .aqua : .darkAqua) }
        let v = Host(rootView: Main(game: game, choices: choices, matrix: matrix))
        v.sizingOptions = []
        window.contentView = v
        window.delegate = self
        window.center()
        window.setFrameAutosaveName("Ethanol")
        window.setContentSize(Main.size)
        let welcome = Portable.enabled && (CommandLine.arguments.contains("--setup-picture") ||
             (!Portable.ready && !testing && !CommandLine.arguments.contains("--directory-test") &&
              !CommandLine.arguments.contains("--faster-picture") && !CommandLine.arguments.contains("--faster-directory-test") && !CommandLine.arguments.contains("--faster") && !CommandLine.arguments.contains("--files") && !CommandLine.arguments.contains("--online") &&
              !UserDefaults.standard.bool(forKey: "dismissedWelcome")))
        if filePlayerTest {
            window.ignoresMouseEvents = true
            window.alphaValue = 0.02
            window.orderBack(nil)
        } else {
            if !welcome { window.makeKeyAndOrderFront(nil) }
            NSApp.activate(ignoringOtherApps: true)
        }
        if welcome { MainActor.assumeIsolated { setup.show(white: choices.white, resume: true) } }
        if CommandLine.arguments.contains("--online") || CommandLine.arguments.contains("--directory-test") { openOnline() }
        if CommandLine.arguments.contains("--faster-picture") || CommandLine.arguments.contains("--faster-directory-test") || CommandLine.arguments.contains("--faster") { openFaster() }
        if CommandLine.arguments.contains("--play-prologue") && !filePlayerTest { startPrologue(); return }
        if testing || CommandLine.arguments.contains("--files") {
            openFiles()
        }
    }
    func applicationDidBecomeActive(_ n: Notification) { matrix.visible = window?.occlusionState.contains(.visible) == true; if !filePlayerTest && !game.busy { game.refreshSetup(); game.look(); choices.reload(); choices.store.reload() } }
    // A window can still be partly visible behind the game. Keep readings live,
    // but spend animation frames only when the launcher is in the foreground.
    func applicationDidResignActive(_ n: Notification) { matrix.visible = false }
    func windowDidChangeOcclusionState(_ n: Notification) { matrix.visible = NSApp.isActive && window.occlusionState.contains(.visible) }
    func applicationShouldTerminateAfterLastWindowClosed(_ a: NSApplication) -> Bool { files == nil && !game.busy }
    func applicationShouldHandleReopen(_ a: NSApplication, hasVisibleWindows v: Bool) -> Bool { if let files { files.reveal() } else if !v { window.makeKeyAndOrderFront(nil) }; return true }
    func applicationSupportsSecureRestorableState(_ a: NSApplication) -> Bool { true }

    @objc private func showAbout() {
        let paragraph = NSMutableParagraphStyle()
        paragraph.alignment = .center
        let credits = NSMutableAttributedString(string: "Built on VODKA 0.9.0\n", attributes: [
            .font: NSFont.boldSystemFont(ofSize: 13), .foregroundColor: NSColor.labelColor,
            .paragraphStyle: paragraph
        ])
        credits.append(NSAttributedString(string: "Thanks to skuza-oss and the VODKA contributors.\nskuza-oss/vodka · GPL-3.0", attributes: [
            .font: NSFont.systemFont(ofSize: 11), .foregroundColor: NSColor.secondaryLabelColor,
            .paragraphStyle: paragraph
        ]))
        NSApp.orderFrontStandardAboutPanel(options: [.applicationVersion: "2.4.4 (preview)", .credits: credits])
    }

    private func menu() {
        let bar = NSMenu()
        func add(_ title: String, _ items: [(String, Selector, String)]) {
            let i = NSMenuItem(), m = NSMenu(title: title)
            for (t, s, k) in items { m.addItem(withTitle: t, action: s, keyEquivalent: k) }
            i.submenu = m; bar.addItem(i)
        }
        add("Ethanol", [("About Ethanol", #selector(showAbout), ""), ("Hide Ethanol", #selector(NSApplication.hide(_:)), "h"), ("Quit Ethanol", #selector(NSApplication.terminate(_:)), "q")])
        add("File", [("Game Files", #selector(openFiles), "2"), ("Missions…", #selector(openMissions), "7"), ("Play Prologue…", #selector(openPrologue), "6"), ("Online", #selector(openOnline), "3"), ("FasterMP…", #selector(openFaster), "5")] + (Portable.enabled ? [("Setup…", #selector(openSetup), ",")] : []))
        add("Edit", [("Cut", #selector(NSText.cut(_:)), "x"), ("Copy", #selector(NSText.copy(_:)), "c"),
                     ("Paste", #selector(NSText.paste(_:)), "v"), ("Select All", #selector(NSText.selectAll(_:)), "a")])
        add("Window", [("Show game", #selector(showGame), "1"), ("Minimize", #selector(NSWindow.performMiniaturize(_:)), "m"), ("Close", #selector(NSWindow.performClose(_:)), "w")])
        if let windowMenu = bar.items.last?.submenu {
            let pause = NSMenuItem(title: "Suspend or Resume Story", action: #selector(suspendStory), keyEquivalent: "r")
            pause.keyEquivalentModifierMask = [.command, .shift]
            pause.target = self
            windowMenu.insertItem(pause, at: 1)
        }
        NSApp.mainMenu = bar
    }
}

let args = CommandLine.arguments
let filePlayerTest = args.contains("--files-smoke-test")
if args.count == 3, args[1] == "--icon" { MainActor.assumeIsolated { Pictures.icon(args[2]) }; exit(0) }
if args.count == 3, args[1] == "--pictures" { MainActor.assumeIsolated { Pictures.all(args[2]) }; exit(0) }
if args.count == 2, args[1] == "--check" { exit(Checks.run()) }
if Portable.enabled {
    _ = umask(0o077)
    Portable.publish()
    if args.contains("--verify-setup") {
        guard Portable.ready && Portable.onlineReady && Portable.canBrowse else { print("Incomplete Python, game, engine, runtime or Online support"); exit(1) }
        do { try Portable.prepareEngine() }
        catch { print(error.localizedDescription); exit(1) }
        guard Places.isLayer(Places.layer), Places.layer == Portable.engine,
              Places.state.path == Portable.root.appendingPathComponent("Story").path,
              Portable.storyOptions(["--native-lit", "--ethanol", "--menu"]).last == Portable.file?.path
        else { exit(1) }
        print("Portable game, engine, runtime and Online checks passed")
        exit(0)
    }
}
let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(filePlayerTest ? .accessory : .regular)
app.run()
