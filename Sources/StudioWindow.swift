import AppKit
import Darwin
import Foundation
import WebKit

// MARK: - Ephemeral Port Picker

private func findFreeLocalPort() -> UInt16 {
    let sock = socket(AF_INET, SOCK_STREAM, 0)
    guard sock >= 0 else { return 0 }
    defer { close(sock) }

    var addr = sockaddr_in()
    addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    addr.sin_family = sa_family_t(AF_INET)
    addr.sin_port = 0
    addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))

    let bindRes = withUnsafePointer(to: &addr) { ptr -> Int32 in
        ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
            Darwin.bind(sock, sa, socklen_t(MemoryLayout<sockaddr_in>.size))
        }
    }
    guard bindRes == 0 else { return 0 }

    var boundAddr = sockaddr_in()
    var len = socklen_t(MemoryLayout<sockaddr_in>.size)
    let nameRes = withUnsafeMutablePointer(to: &boundAddr) { ptr -> Int32 in
        ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
            getsockname(sock, sa, &len)
        }
    }
    guard nameRes == 0 else { return 0 }
    return UInt16(bigEndian: boundAddr.sin_port)
}

// MARK: - Read-only localhost viewer

private final class BackendServer {
    private var process: Process?
    private var probe: URLSession?
    private var fixture: URL?
    private(set) var page: URL?
    private(set) var folder: URL?

    // Setup can publish a different folder or interpreter between openings.
    private func setting(_ name: String) -> String? {
        guard let value = getenv(name), value.pointee != 0 else { return nil }
        return String(cString: value)
    }

    private func makeFixture() throws -> URL {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("Ethanol Files " + UUID().uuidString)
        try fm.createDirectory(at: root, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        fixture = root
        let nested = root.appendingPathComponent("Sample folder")
        try fm.createDirectory(at: nested, withIntermediateDirectories: false)
        try "<sample>Read only</sample>".write(to: nested.appendingPathComponent("Sample.xml"), atomically: true, encoding: .utf8)
        var header = Data(repeating: 0, count: 64)
        header.replaceSubrange(0..<4, with: "9FPR".utf8)
        header[4] = 64
        try header.write(to: root.appendingPathComponent("Sample.rpf"))
        return root
    }

    func start(testing: Bool, onReady: @escaping (URL) -> Void, onFailure: @escaping (String) -> Void) {
        guard let script = Bundle.main.resourceURL?.appendingPathComponent("rpf9-studio/rpf9/portable.py"),
              FileManager.default.isReadableFile(atPath: script.path) else {
            onFailure("The file viewer is missing from this copy of Ethanol.")
            return
        }
        guard let python = setting("ETHANOL_PYTHON"), python.hasPrefix("/"),
              FileManager.default.isExecutableFile(atPath: python) else {
            onFailure("Install Python 3.12–3.14 and reopen Ethanol Setup.")
            return
        }
        let port = findFreeLocalPort()
        let session = UUID().uuidString
        guard port != 0, let url = URL(string: "http://127.0.0.1:\(port)/\(session)/") else {
            onFailure("Could not reserve a local port for the file viewer.")
            return
        }
        page = url
        do {
            if testing {
                folder = try makeFixture()
            } else if let directory = setting("ETHANOL_GAME_DIR"), directory.hasPrefix("/") {
                folder = URL(fileURLWithPath: directory, isDirectory: true)
            }
        } catch {
            onFailure("Could not prepare the file viewer test folder.")
            return
        }
        guard let folder else {
            onFailure("Attach the folder containing your .rpf files in Ethanol Setup.")
            return
        }

        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: python)
        proc.currentDirectoryURL = script.deletingLastPathComponent()
        proc.arguments = ["-I", "-B", "-u", script.path, "--port", "\(port)", "--parent-pid", "\(getpid())"]
        proc.environment = ["ETHANOL_GAME_DIR": folder.path, "ETHANOL_FILE_SESSION": session]
        proc.standardOutput = FileHandle.nullDevice
        // Python diagnostics can include private paths. Use fixed UI messages.
        proc.standardError = FileHandle.nullDevice
        do {
            try proc.run()
        } catch {
            onFailure("Install Python 3.12–3.14 and reopen Ethanol Setup.")
            return
        }
        process = proc
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 0.5
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        probe = URLSession(configuration: config)
        checkReady(url, deadline: Date().addingTimeInterval(15), onReady: onReady, onFailure: onFailure)
    }

    // Process and URLSession state are managed on the main queue. A closed
    // window must never start another poll or load a stale session.
    private func checkReady(_ url: URL, deadline: Date, onReady: @escaping (URL) -> Void,
                            onFailure: @escaping (String) -> Void) {
        guard let process, let probe else { return }
        guard process.isRunning else {
            onFailure("The file viewer stopped. Check access to the attached folder in Ethanol Setup.")
            return
        }
        guard Date() < deadline else {
            onFailure("The file viewer took too long to open. Check that the attached drive is available.")
            return
        }
        let health = url.appendingPathComponent("api/info")
        probe.dataTask(with: health) { [weak self] data, response, _ in
            let status = (response as? HTTPURLResponse)?.statusCode
            let info = data.flatMap { try? JSONDecoder().decode([String: Bool].self, from: $0) }
            let ready = status == 200 && response?.url == health && info?["portable"] == true
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.06) {
                guard let self, self.page == url else { return }
                if ready && self.process?.isRunning == true {
                    self.probe?.finishTasksAndInvalidate()
                    self.probe = nil
                    onReady(url)
                } else {
                    self.checkReady(url, deadline: deadline, onReady: onReady, onFailure: onFailure)
                }
            }
        }.resume()
    }

    func stop() {
        page = nil
        probe?.invalidateAndCancel()
        probe = nil
        if let proc = process, proc.isRunning {
            proc.terminate()
            let end = Date().addingTimeInterval(1)
            while proc.isRunning && Date() < end { usleep(20_000) }
            if proc.isRunning { kill(proc.processIdentifier, SIGKILL) }
        }
        process = nil
        // Only a directory created by makeFixture() can reach this cleanup.
        if let fixture { try? FileManager.default.removeItem(at: fixture) }
        fixture = nil
        folder = nil
    }
}

// MARK: - Dark Native Splash Overlay

private final class SplashOverlayView: NSView {
    private let titleLabel = NSTextField(labelWithString: "ETHANOL")
    private let statusLabel = NSTextField(labelWithString: "OPENING GAME FILES")
    private let spinner = NSProgressIndicator()

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        wantsLayer = true
        layer?.backgroundColor = NSColor(calibratedRed: 0.035, green: 0.039, blue: 0.051, alpha: 1.0).cgColor

        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .centerX
        stack.spacing = 12
        stack.translatesAutoresizingMaskIntoConstraints = false

        let iconBox = NSImageView(image: NSApp.applicationIconImage)
        iconBox.imageScaling = .scaleProportionallyUpOrDown
        iconBox.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            iconBox.widthAnchor.constraint(equalToConstant: 88),
            iconBox.heightAnchor.constraint(equalToConstant: 88),
        ])

        titleLabel.font = NSFont.monospacedSystemFont(ofSize: 18, weight: .semibold)
        titleLabel.textColor = NSColor(white: 0.94, alpha: 1.0)

        statusLabel.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        statusLabel.textColor = NSColor(white: 0.58, alpha: 1.0)
        statusLabel.maximumNumberOfLines = 6
        statusLabel.lineBreakMode = .byWordWrapping
        statusLabel.alignment = .center
        statusLabel.preferredMaxLayoutWidth = 460

        spinner.style = .spinning
        spinner.controlSize = .small
        spinner.startAnimation(nil)

        stack.addArrangedSubview(iconBox)
        stack.addArrangedSubview(titleLabel)
        stack.addArrangedSubview(statusLabel)
        stack.addArrangedSubview(spinner)

        addSubview(stack)
        NSLayoutConstraint.activate([
            stack.centerXAnchor.constraint(equalTo: centerXAnchor),
            stack.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func showError(_ message: String) {
        spinner.stopAnimation(nil)
        spinner.isHidden = true
        statusLabel.textColor = NSColor(calibratedRed: 0.97, green: 0.44, blue: 0.44, alpha: 1.0)
        statusLabel.stringValue = message
    }
}

// MARK: - Integrated Game Files window

final class StudioWindow: NSObject, NSWindowDelegate, WKNavigationDelegate, WKScriptMessageHandler {
    private let backend = BackendServer()
    private let testing = CommandLine.arguments.contains("--files-smoke-test")
    private var window: NSWindow!
    private var webView: WKWebView!
    private var splashView: SplashOverlayView!
    private var currentZoom: CGFloat = 1
    private var didClose: (() -> Void)?

    func present(white: Bool, didClose: @escaping () -> Void) {
        self.didClose = didClose
        setupMenuBar()
        setupWindow(white: white)
        backend.start(testing: testing, onReady: { [weak self] url in
            self?.webView.load(URLRequest(url: url))
        }, onFailure: { [weak self] message in
            self?.fail(message)
        })
        if testing {
            DispatchQueue.main.asyncAfter(deadline: .now() + 40) { [weak self] in
                guard let self, self.didClose != nil else { return }
                self.fail("File viewer test timed out.")
            }
        }
    }

    private func fail(_ message: String) {
        backend.stop()
        if testing {
            fputs("Ethanol file browser failed. \(message)\n", stderr)
            exit(1)
        }
        splashView.alphaValue = 1
        splashView.isHidden = false
        splashView.showError(message)
    }

    func reveal() {
        if window.isMiniaturized { window.deminiaturize(nil) }
        window.makeKeyAndOrderFront(nil)
    }

    func shutdown() {
        didClose = nil
        webView?.configuration.userContentController.removeScriptMessageHandler(forName: "nativeHost")
        webView?.navigationDelegate = nil
        webView?.stopLoading()
        backend.stop()
    }

    func returnForMission() { launcher() }
    @objc private func launcher() { window.close() }

    func windowWillClose(_ notification: Notification) {
        guard let closed = notification.object as? NSWindow, closed === window, let callback = didClose else { return }
        shutdown()
        callback()
    }

    private func setupWindow(white: Bool) {
        let initialRect = NSRect(x: 0, y: 0, width: 1440, height: 900)
        let style: NSWindow.StyleMask = [
            .titled, .closable, .miniaturizable, .resizable, .fullSizeContentView,
        ]
        window = NSWindow(contentRect: initialRect, styleMask: style, backing: .buffered, defer: false)
        window.title = "Ethanol · Game files"
        window.isReleasedWhenClosed = false
        window.titleVisibility = .hidden
        window.titlebarAppearsTransparent = true
        window.isMovableByWindowBackground = false
        window.appearance = NSAppearance(named: white ? .aqua : .darkAqua)
        window.backgroundColor = white ? .white : .black
        window.minSize = NSSize(width: 1024, height: 640)
        window.delegate = self
        window.center()

        let container = NSView(frame: initialRect)
        container.autoresizingMask = [.width, .height]
        container.wantsLayer = true
        container.layer?.backgroundColor = window.backgroundColor.cgColor

        let config = WKWebViewConfiguration()
        config.websiteDataStore = .nonPersistent()
        let ucc = config.userContentController
        ucc.addUserScript(WKUserScript(
            source: "window.ethanolAppearance = '\(white ? "light" : "dark")';",
            injectionTime: .atDocumentStart, forMainFrameOnly: true))
        ucc.addUserScript(WKUserScript(
            source: "document.body.classList.add('mac-native')",
            injectionTime: .atDocumentEnd, forMainFrameOnly: true))
        ucc.add(self, name: "nativeHost")

        webView = WKWebView(frame: container.bounds, configuration: config)
        webView.autoresizingMask = [.width, .height]
        webView.navigationDelegate = self
        webView.setValue(false, forKey: "drawsBackground")
        webView.alphaValue = 0.0

        splashView = SplashOverlayView(frame: container.bounds)
        splashView.autoresizingMask = [.width, .height]
        splashView.layer?.backgroundColor = window.backgroundColor.cgColor
        if white {
            splashView.subviews.flatMap { $0.subviews }.compactMap { $0 as? NSTextField }.forEach { $0.textColor = .black }
        }

        container.addSubview(webView)
        container.addSubview(splashView)
        window.contentView = container
        if testing {
            window.ignoresMouseEvents = true
            window.alphaValue = 0.02
            window.orderBack(nil)
        } else {
            window.makeKeyAndOrderFront(nil)
            NSApp.activate(ignoringOtherApps: true)
        }
    }

    // The viewer is a single document. Fetches and media are same-origin
    // resources, and no link should navigate the native host elsewhere.
    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        let allowed = backend.page != nil && navigationAction.request.url == backend.page &&
                      navigationAction.targetFrame?.isMainFrame == true
        decisionHandler(allowed ? .allow : .cancel)
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        guard (error as NSError).code != NSURLErrorCancelled else { return }
        fail("The local file viewer could not open.")
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        guard webView.url == backend.page, backend.page != nil else { return }
        if testing { testFileBrowser() }
        NSAnimationContext.runAnimationGroup({ ctx in
            ctx.duration = 0.22
            self.webView.animator().alphaValue = 1
            self.splashView.animator().alphaValue = 0
        }, completionHandler: {
            self.splashView.isHidden = true
        })
    }

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        let origin = message.frameInfo.securityOrigin
        guard let page = backend.page, message.name == "nativeHost", message.webView === webView,
              message.frameInfo.isMainFrame, webView.url == page,
              origin.protocol == "http", origin.host == "127.0.0.1", origin.port == page.port,
              let dict = message.body as? [String: Any], let action = dict["action"] as? String else { return }
        switch action {
        case "launcher": launcher()
        case "openingMission":
            guard !filePlayerTest else { return }
            DispatchQueue.main.async { (NSApp.delegate as? AppDelegate)?.openMissions() }
        case "dragWindow":
            if let event = NSApp.currentEvent { window.performDrag(with: event) }
        case "zoomWindow": window.performZoom(nil)
        default: break
        }
    }

    // Use the packaged UI and server, but never scan or open the attached game.
    private func testFileBrowser() {
        webView.callAsyncJavaScript("""
            const $ = id => document.getElementById(id);
            const rows = () => [...document.querySelectorAll('[data-raw-idx]')];
            const waitFor = async (predicate, message) => {
              for (let i=0; i<80; ++i) {
                if (predicate()) return;
                await new Promise(resolve => setTimeout(resolve, 75));
              }
              throw Error(message);
            };
            await waitFor(() => rows().length === 2, 'missing fixture inventory');
            const type = $('fileType'), search = $('globalSearch');
            type.value = '.rpf';
            type.dispatchEvent(new Event('change'));
            if (rows().length !== 1 || rows()[0].title !== 'Sample.rpf') throw Error('archive filter');
            rows()[0].click();
            await waitFor(() => document.querySelectorAll('#detail tbody tr').length === 5, 'public fields');
            type.value = '';
            type.dispatchEvent(new Event('change'));
            window.__rpf9FocusSearch();
            search.value = 'Sample folder';
            search.dispatchEvent(new Event('input'));
            if (rows().length !== 1 || rows()[0].title !== 'Sample folder/Sample.xml') throw Error('folder search');
            rows()[0].click();
            await waitFor(() => document.querySelector('#detail pre')?.textContent === '<sample>Read only</sample>', 'text preview');
            if (!$('returnLauncher').offsetWidth) throw Error('launcher button');
            return true;
            """, arguments: [:], in: nil, in: .page) { [weak self] result in
            guard let self, self.didClose != nil else { return }
            switch result {
            case .success:
                print("Ethanol file browser PASS (synthetic files)")
                self.webView.evaluateJavaScript("document.getElementById('returnLauncher').click()", completionHandler: nil)
            case .failure:
                self.fail("The synthetic file viewer check failed.")
            }
        }
    }

    // MARK: - Native Menu Bar

    private func setupMenuBar() {
        let mainMenu = NSMenu()

        // App Menu
        let appMenuItem = NSMenuItem()
        let appMenu = NSMenu(title: "Ethanol")
        appMenu.addItem(withTitle: "About Ethanol", action: #selector(showAbout), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Hide Ethanol", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let hideOthers = appMenu.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        hideOthers.keyEquivalentModifierMask = [.command, .option]
        appMenu.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Quit Ethanol", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appMenuItem.submenu = appMenu
        mainMenu.addItem(appMenuItem)

        // File Menu
        let fileMenuItem = NSMenuItem()
        let fileMenu = NSMenu(title: "File")
        fileMenu.addItem(withTitle: "Back to Launcher", action: #selector(launcher), keyEquivalent: "1")
        let replay = fileMenu.addItem(withTitle: "Missions…", action: #selector(AppDelegate.openMissions), keyEquivalent: "7")
        replay.target = NSApp.delegate
        fileMenu.addItem(withTitle: "Show Game Folder in Finder", action: #selector(showGameFolder), keyEquivalent: "o")
        fileMenu.addItem(.separator())
        fileMenu.addItem(withTitle: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        fileMenuItem.submenu = fileMenu
        mainMenu.addItem(fileMenuItem)

        // Edit Menu (enables Cmd+C/V/X/A/Z seamlessly inside WKWebView)
        let editMenuItem = NSMenuItem()
        let editMenu = NSMenu(title: "Edit")
        editMenu.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
        let redo = editMenu.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "z")
        redo.keyEquivalentModifierMask = [.command, .shift]
        editMenu.addItem(.separator())
        editMenu.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        editMenu.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        editMenu.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        editMenu.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        editMenu.addItem(.separator())
        editMenu.addItem(withTitle: "Find Game Files…", action: #selector(focusSearch), keyEquivalent: "f")
        editMenuItem.submenu = editMenu
        mainMenu.addItem(editMenuItem)

        // View Menu
        let viewMenuItem = NSMenuItem()
        let viewMenu = NSMenu(title: "View")
        viewMenu.addItem(withTitle: "Reload", action: #selector(reloadWebView), keyEquivalent: "r")
        viewMenu.addItem(.separator())
        viewMenu.addItem(withTitle: "Actual Size", action: #selector(zoomReset), keyEquivalent: "0")
        viewMenu.addItem(withTitle: "Zoom In", action: #selector(zoomIn), keyEquivalent: "+")
        viewMenu.addItem(withTitle: "Zoom Out", action: #selector(zoomOut), keyEquivalent: "-")
        viewMenu.addItem(.separator())
        let fsItem = viewMenu.addItem(withTitle: "Enter Full Screen", action: #selector(NSWindow.toggleFullScreen(_:)), keyEquivalent: "f")
        fsItem.keyEquivalentModifierMask = [.command, .control]
        viewMenuItem.submenu = viewMenu
        mainMenu.addItem(viewMenuItem)

        // Window Menu
        let windowMenuItem = NSMenuItem()
        let windowMenu = NSMenu(title: "Window")
        windowMenu.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        windowMenu.addItem(withTitle: "Zoom", action: #selector(NSWindow.performZoom(_:)), keyEquivalent: "")
        windowMenu.addItem(.separator())
        windowMenu.addItem(withTitle: "Bring All to Front", action: #selector(NSApplication.arrangeInFront(_:)), keyEquivalent: "")
        windowMenuItem.submenu = windowMenu
        mainMenu.addItem(windowMenuItem)

        for menu in [appMenu, fileMenu, editMenu, viewMenu, windowMenu] {
            for item in menu.items {
                if let action = item.action, responds(to: action) { item.target = self }
            }
        }
        NSApp.mainMenu = mainMenu
        NSApp.windowsMenu = windowMenu
    }

    // MARK: - Menu Actions

    @objc private func showAbout() {
        let alert = NSAlert()
        alert.messageText = "Ethanol Integrated"
        alert.informativeText = "Read-only game file browser for macOS.\n\nGame folder\n\(backend.folder?.lastPathComponent ?? "Unavailable")"
        alert.alertStyle = .informational
        alert.runModal()
    }

    @objc private func focusSearch() {
        webView.evaluateJavaScript("window.__rpf9FocusSearch && window.__rpf9FocusSearch();", completionHandler: nil)
    }

    @objc private func reloadWebView() {
        webView.reload()
    }

    @objc private func zoomReset() {
        currentZoom = 1.0
        webView.pageZoom = currentZoom
    }

    @objc private func zoomIn() {
        currentZoom = min(1.8, currentZoom + 0.1)
        webView.pageZoom = currentZoom
    }

    @objc private func zoomOut() {
        currentZoom = max(0.7, currentZoom - 0.1)
        webView.pageZoom = currentZoom
    }

    @objc private func showGameFolder() {
        guard let folder = backend.folder else { return }
        NSWorkspace.shared.activateFileViewerSelecting([folder])
    }
}
