import AppKit

/// A window behind the launcher keeps macOS compositing the whole desktop.
/// On a fresh Play or Join, give the game the foreground once its window is ready.
/// Cancel on any app switch. Never compete with a player switching away.
final class OnlinePresentation {
    private let session: String?
    private let storyFolder: URL
    private var deadline: TimeInterval?
    private var cancelled = false
    private var checking = false
    private var resign: NSObjectProtocol?

    init?(session: String? = nil, storyFolder: URL = Places.logs) {
        guard NSApp.isActive else { return nil }
        if let session, UUID(uuidString: session) == nil { return nil }
        self.session = session
        self.storyFolder = storyFolder
        resign = NotificationCenter.default.addObserver(forName: NSApplication.didResignActiveNotification,
            object: NSApp, queue: .main) { [weak self] _ in self?.cancelled = true }
    }

    deinit { if let resign { NotificationCenter.default.removeObserver(resign) } }

    static func matches(_ log: URL, session: String) -> Bool {
        let path = log.standardizedFileURL
        return UUID(uuidString: session) != nil &&
            ["VI-MP", "FasterMP"].contains(where: { path.deletingLastPathComponent().path.hasSuffix("/Ethanol Integrated/\($0)/Sessions/\(session)/logs") }) &&
            path.lastPathComponent.hasPrefix("vodka_") && path.pathExtension == "log"
    }

    static func matchesStory(_ log: URL, folder: URL) -> Bool {
        let path = log.standardizedFileURL
        return path.deletingLastPathComponent().path == folder.standardizedFileURL.path &&
            path.lastPathComponent.hasPrefix("vodka_") && path.pathExtension == "log"
    }

    // Wine reparents its game to launchd. Match the open session log instead of guessing
    // from a window title, or picking a different Wine app that happened to start first.
    static func owner(of log: URL) -> pid_t? {
        let p = Process(), pipe = Pipe()
        p.executableURL = URL(fileURLWithPath: "/usr/sbin/lsof")
        p.environment = ClientPrivacy.childEnvironment()
        p.arguments = ["-nP", "-t", "-a", "-c", "vodka.exe", log.path]
        p.standardOutput = pipe
        p.standardError = FileHandle.nullDevice
        guard (try? p.run()) != nil else { return nil }
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        guard p.terminationStatus == 0 else { return nil }
        return pid_t(String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines))
    }

    private var ready: Bool {
        !cancelled && NSApp.isActive && NSApp.modalWindow == nil &&
            ProcessInfo.processInfo.systemUptime < (deadline ?? .infinity)
    }

    func poll(log: URL) {
        guard ready, !checking, FileManager.default.fileExists(atPath: log.path) else { return }
        guard session.map({ Self.matches(log, session: $0) }) ?? Self.matchesStory(log, folder: storyFolder) else { return }
        // Client verification and the page host start before the renderer does.
        if deadline == nil { deadline = ProcessInfo.processInfo.systemUptime + 20 }
        checking = true
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let pid = OnlinePresentation.owner(of: log)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.checking = false
                guard self.ready, let pid, let target = NSRunningApplication(processIdentifier: pid),
                      target.executableURL?.lastPathComponent.lowercased().hasPrefix("wine") == true,
                      let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                          kCGNullWindowID) as? [[String:Any]],
                      windows.contains(where: { window in
                          guard window[kCGWindowOwnerPID as String] as? pid_t == pid,
                                let bounds = window[kCGWindowBounds as String] as? NSDictionary,
                                let r = CGRect(dictionaryRepresentation: bounds) else { return false }
                          return r.width >= 480 && r.height >= 270
                      }) else { return }
                if target.activate(options: []) { self.cancelled = true }
            }
        }
    }
}
