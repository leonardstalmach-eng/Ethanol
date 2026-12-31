import AppKit
import SwiftUI

/// Keep installation progress when the player switches tabs or closes Online.
@MainActor
final class FasterController: ObservableObject {
    @Published private(set) var installed = false
    @Published private(set) var ready = false
    @Published private(set) var working = false
    @Published private(set) var message = ""
    private var installer: Process?
    weak var onlineWindow: NSWindow?
    @Published private(set) var rows: [FasterServer]?
    @Published private(set) var loading = false
    @Published private(set) var directoryError: String?
    @Published var query = ""
    @Published var selected: FasterServer?
    private var request: Task<Void, Never>?

    func dismissDirectory() {
        request?.cancel()
        request = nil
        rows = nil
        selected = nil
        query = ""
        loading = false
        directoryError = nil
    }

    func browse(test view: NSView? = nil) {
        dismissDirectory()
        rows = []
        loading = true
        request = Task { [weak self] in
            do {
                let entries = try await FasterDirectory.load()
                guard !Task.isCancelled, let self else { return }
                self.rows = entries
                self.loading = false
                if let view { try await FasterDirectory.capture(view, rows: entries) }
            } catch {
                if view != nil { print("FASTER_DIRECTORY_FAIL"); exit(1) }
                guard !Task.isCancelled else { return }
                self?.directoryError = "Couldn’t load the directory. Try Refresh."
                self?.loading = false
            }
        }
    }

    func refresh() {
        guard !working else { return }
        let files = Portable.fasterFiles
        let setup = Portable.ready
        if installed != files || ready != setup { message = "" }
        installed = files
        ready = setup
    }

    private func canProceed(_ app: AppDelegate) -> Bool {
        guard !working else { return false }
        app.game.look()
        guard !app.game.busy else {
            message = "Close your current game first."
            return false
        }
        refresh()
        return true
    }

    func install() {
        guard let app = NSApp.delegate as? AppDelegate, canProceed(app) else { return }
        let python = Portable.assets.appendingPathComponent("Python/bin/python3.12")
        let helper = Portable.assets.appendingPathComponent("install_faster.py")
        guard FileManager.default.isExecutableFile(atPath: python.path), Portable.nonempty(helper) else {
            message = "Installer missing. Reinstall Ethanol from a fresh copy."
            return
        }
        let job = Process()
        job.executableURL = python
        job.arguments = ["-IB", helper.path, "--dest", Portable.faster.path]
        job.environment = ClientPrivacy.childEnvironment()
        // A helper error can include local paths. Never display raw output.
        job.standardInput = FileHandle.nullDevice
        job.standardOutput = FileHandle.nullDevice
        job.standardError = FileHandle.nullDevice
        job.terminationHandler = { [weak self] finished in
            DispatchQueue.main.async {
                guard let self, self.installer === finished else { return }
                self.installer = nil
                self.working = false
                self.refresh()
                let success = finished.terminationReason == .exit && finished.terminationStatus == 0 && self.installed
                self.message = success ? "FasterMP files verified." :
                    "Couldn’t verify FasterMP. Check your connection and the client files, then try again."
            }
        }
        installer = job
        working = true
        message = installed ? "Verifying FasterMP…" : "Downloading and verifying FasterMP…"
        do { try job.run() }
        catch {
            installer = nil
            working = false
            message = "Couldn’t start the installer. Reopen Ethanol and try again."
        }
    }

    func play(server: FasterServer? = nil) {
        guard let window = onlineWindow, window.isVisible, window.attachedSheet == nil,
              let app = NSApp.delegate as? AppDelegate, canProceed(app) else { return }
        guard ready else { app.openSetup(); return }
        guard installed else { message = "Download FasterMP first."; return }
        if let server {
            guard server.joinable, selected == server, rows?.contains(server) == true else { return }
        }
        message = ""
        let alert = NSAlert()
        alert.messageText = server.map { "Join \($0.address) with FasterMP?" } ?? "Start FasterMP?"
        let destination = server.map { "\($0.name)\n\($0.address)" } ?? "FasterMP may reconnect to your last server automatically."
        alert.informativeText = """
        \(destination)

        Joining shares your IP address, player name and public identity key with the server. FasterMP can download and run server scripts. Continue only if you trust the server.

        FasterMP uses a separate Online profile. If the multiplayer host fails to start, Ethanol closes that session. At the account picker, press Enter or A for Player. F8 opens the in-game browser.
        """
        alert.addButton(withTitle: server == nil ? "Start FasterMP" : "Join server")
        alert.addButton(withTitle: "Cancel")
        // The confirmation is opt-in per launch. Never reuse this for Story,
        // new player setup, or a reconnect without a selected destination.
        let player = NSButton(checkboxWithTitle: "Select Player once at startup", target: nil, action: nil)
        if server?.mode == "free" {
            player.state = .off
            player.toolTip = "Sends one A press at the account picker. Leave off if you prefer to press Enter yourself."
            player.sizeToFit()
            alert.accessoryView = player
        }
        alert.beginSheetModal(for: window) { [weak self, weak window] answer in
            guard answer == .alertFirstButtonReturn, let self, let window, self.onlineWindow === window, window.isVisible,
                  let app = NSApp.delegate as? AppDelegate, self.canProceed(app) else { return }
            guard self.ready else { app.openSetup(); return }
            guard self.installed else { self.message = "Download FasterMP first."; return }
            if let server {
                guard self.selected == server, self.rows?.contains(server) == true else { return }
            }
            app.game.start([], faster: true, fasterTarget: server?.target,
                           selectPlayer: server?.mode == "free" && player.state == .on)
            app.window.makeKeyAndOrderFront(nil)
            window.close()
        }
    }
}

@MainActor
struct FasterPanel: View {
    @ObservedObject var model: FasterController
    @Environment(\.look) private var look

    var body: some View {
        VStack(spacing: 16) {
            HStack(alignment: .bottom) {
                DotText(text: "FASTERMP", pitch: 5)
                Spacer()
                Caption(text: "Online profile", strength: 0.9)
            }
            if model.rows != nil {
                FasterBrowser(model: model)
            } else {
                VStack(spacing: 12) {
                    key
                    Text("Choose where to play")
                        .font(.system(size: 24, weight: .semibold)).tracking(-0.4)
                        .accessibilityAddTraits(.isHeader)
                    Text("Select a server and choose Join.\nYour Story saves stay separate.")
                        .font(.system(size: 14)).lineSpacing(3)
                        .foregroundStyle(look.ink.opacity(0.78))
                    Button { model.browse() } label: {
                        Label("Browse servers", systemImage: "globe")
                            .font(.system(size: 13, weight: .semibold))
                            .padding(.horizontal, 22).frame(height: 37)
                            .background(look.ink.opacity(0.12), in: Capsule())
                    }.buttonStyle(Press()).help("Request public listings from fastermp.app")
                }
                .multilineTextAlignment(.center)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(look.ink.opacity(0.06), in: RoundedRectangle(cornerRadius: 22))
            }
            controls
        }
        .padding(.top, 8)
    }

    private var key: some View {
        ZStack {
            Canvas { context, size in
                for x in -12...12 where abs(x) > 3 {
                    for y in -2...2 {
                        let point = CGRect(x: size.width / 2 + CGFloat(x) * 13 - 1.7,
                                           y: size.height / 2 + CGFloat(y) * 13 - 1.7, width: 3.4, height: 3.4)
                        context.fill(Path(ellipseIn: point),
                                     with: .color(look.ink.opacity(Double(15 - abs(x) - abs(y)) * 0.032)))
                    }
                }
            }
            DotText(text: "F8", pitch: 3.6)
                .frame(width: 76, height: 60)
                .background(look.ink.opacity(0.08), in: RoundedRectangle(cornerRadius: 14))
                .overlay(RoundedRectangle(cornerRadius: 14).stroke(look.ink.opacity(0.6)))
        }
        .frame(height: 76).accessibilityHidden(true)
    }

    private var status: String {
        if !model.message.isEmpty { return model.message }
        if !model.installed { return "Optional client · 21 MB from fastermp.app" }
        if model.ready, model.rows != nil { return model.selected?.address ?? "Select a server to test joining." }
        return model.ready ? "Installed · Files checked at launch" : "Connect your game and finish Mac setup."
    }

    private var buttonTitle: String {
        if !model.installed { return "DOWNLOAD FASTERMP" }
        if !model.ready { return "FINISH SETUP" }
        return model.selected == nil ? "PLAY FASTERMP" : "JOIN"
    }

    private var controls: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                if model.working { ProgressView().controlSize(.small) }
                Text(status)
                    .font(.system(size: 13, weight: .medium, design: .monospaced))
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 0)
                if !model.working {
                    if model.installed {
                        TextButton(title: "Verify", help: "Check FasterMP files and download missing ones",
                                   action: model.install)
                    }
                    Button {
                        if model.installed { model.play(server: model.selected) } else { model.install() }
                    } label: {
                        Text(buttonTitle)
                            .font(.system(size: 12, weight: .semibold, design: .monospaced))
                            .kerning(0.6).fixedSize().foregroundStyle(look.paper)
                            .padding(.horizontal, 22).frame(height: 42)
                            .background(look.ink, in: Capsule()).contentShape(Capsule())
                    }.buttonStyle(Press())
                }
            }.frame(minHeight: 42)
            Text("Join only servers you trust. Servers see your IP address and public name. FasterMP can download and run scripts from them.")
                .font(.system(size: 12)).opacity(0.78).fixedSize(horizontal: false, vertical: true)
        }
        .padding(18).background(look.ink.opacity(0.08), in: RoundedRectangle(cornerRadius: 22))
    }
}
