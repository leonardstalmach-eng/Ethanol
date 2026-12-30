import AppKit
import Darwin
import notify

/// A short-lived handle for one Story launch. Never persisted or reused on reattachment.
final class StoryHold {
    let request = Places.logs.appendingPathComponent("story-" + UUID().uuidString + ".hold")
    private var ticket = ""
    private var ack: URL { request.appendingPathExtension("hidden") }
    private var drained: URL { request.appendingPathExtension("drained") }

    // Only the renderer can confirm that no Metal work remains in flight.
    // Its gate is bounded to four seconds, so never trust a delayed response.
    static func freshDrain(_ url: URL, for token: String, now: Date = Date()) -> Bool {
        guard !token.isEmpty, let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              attrs[.type] as? FileAttributeType == .typeRegular,
              let modified = attrs[.modificationDate] as? Date,
              (-0.1...1.0).contains(now.timeIntervalSince(modified)),
              (attrs[.size] as? NSNumber)?.intValue == token.utf8.count else { return false }
        return (try? Data(contentsOf: url)) == Data(token.utf8)
    }

    private func signalWindow() {
        notify_post("user.uid.\(getuid()).org.ethanol.\(request.lastPathComponent)")
    }
    private func clearTicket() {
        try? FileManager.default.removeItem(at: request)
        try? FileManager.default.removeItem(at: ack)
        try? FileManager.default.removeItem(at: drained)
        signalWindow()
    }
    private func offscreen(_ pid: pid_t) -> Bool {
        guard let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                                     kCGNullWindowID) as? [[String:Any]] else { return false }
        return !windows.contains { ($0[kCGWindowOwnerPID as String] as? Int32) == pid &&
                                    ($0[kCGWindowLayer as String] as? Int) == 0 }
    }
    private(set) var renderer: NSRunningApplication?
    private(set) var started: Date?
    private(set) var transitioning = false
    var holding: Bool { started != nil }

    static func allowed(online: Bool, local: Bool, live: Bool, compiling: Bool, age: Double) -> Bool {
        !online && local && live && !compiling && age >= -1 && age < 10
    }

    /// A valid Story log and the exact engine path must identify the same live process.
    func pause(log: URL, owner: Process, finished: @escaping (Bool) -> Void) {
        guard !holding, !transitioning, owner.isRunning, OnlinePresentation.matchesStory(log, folder: Places.logs) else {
            finished(false); return
        }
        transitioning = true
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let pid = OnlinePresentation.owner(of: log)
            let owned = pid.map { Game.gamePids().contains($0) } ?? false
            DispatchQueue.main.async {
                guard let self, self.transitioning else { return }
                guard owned, owner.isRunning, let pid, pid > 1, let app = NSRunningApplication(processIdentifier: pid),
                      !app.isTerminated, app.executableURL?.lastPathComponent.lowercased().hasPrefix("wine") == true else {
                    self.transitioning = false; finished(false); return
                }
                self.renderer = app
                self.ticket = "\(pid) \(getpid()) \(UUID().uuidString)\n"
                do {
                    try Data(self.ticket.utf8).write(to: self.request, options: .atomic)
                } catch {
                    self.renderer = nil
                    self.transitioning = false
                    finished(false)
                    return
                }
                self.signalWindow()
                self.finishHiding(owner: owner, app: app, attempts: 25, finished: finished)
            }
        }
    }

    private func finishHiding(owner: Process, app: NSRunningApplication, attempts: Int, finished: @escaping (Bool) -> Void) {
        guard transitioning else { return }
        let hidden = (try? String(contentsOf: ack, encoding: .utf8)) == ticket && offscreen(app.processIdentifier)
        let ready = hidden && Self.freshDrain(drained, for: ticket)
        if !ready && attempts > 0 && !app.isTerminated {
            DispatchQueue.main.asyncAfter(deadline: .now()+0.08) { [weak self] in
                self?.finishHiding(owner: owner, app: app, attempts: attempts-1, finished: finished)
            }
            return
        }
        transitioning = false
        let pid = app.processIdentifier
        do {
            guard ready, !app.isTerminated, owner.isRunning, Game.gamePids().contains(pid),
                  Self.freshDrain(drained, for: ticket) else {
                throw CocoaError(.executableNotLoadable)
            }
            guard !app.isTerminated, kill(pid, SIGSTOP) == 0 else { throw CocoaError(.executableNotLoadable) }
            started = Date()
            finished(true)
        } catch {
            clearTicket()
            if !app.isTerminated { _ = app.unhide() }
            renderer = nil
            finished(false)
        }
    }

    @discardableResult func resume(show: Bool) -> Bool {
        transitioning = false
        guard let app = renderer else { return true }
        if holding && !app.isTerminated {
            let pid = app.processIdentifier
            guard pid > 1 else { return false }
            // The shim excludes only the confirmed sleep from its GPU watchdog.
            do {
                let event = (show ? "show " : "exit ") + ticket
                try Data(event.utf8).write(to: request.appendingPathExtension("wake"), options: .atomic)
            } catch {
                // A failed manual wake can be retried. Never strand a stopped renderer on exit.
                if show { return false }
            }
            if show && NSApp.isActive { NSApp.yieldActivation(to: app) }
            guard kill(pid, SIGCONT) == 0 || errno == ESRCH else { return false }
        }
        started = nil
        renderer = nil
        clearTicket()
        if !app.isTerminated {
            _ = app.unhide()
            if show { activateWhenVisible(app, attempts: 20) }
        }
        return true
    }

    private func activateWhenVisible(_ app: NSRunningApplication, attempts: Int) {
        guard !holding, !transitioning, !app.isTerminated else { return }
        if offscreen(app.processIdentifier) {
            guard attempts > 0 else { return }
            DispatchQueue.main.asyncAfter(deadline: .now()+0.05) { [weak self] in
                self?.activateWhenVisible(app, attempts: attempts-1)
            }
            return
        }
        // Wine can finish an asynchronous focus change just after ordering in.
        // Retry only while the launcher is still the user's frontmost app.
        _ = app.activate(options: [])
        DispatchQueue.main.asyncAfter(deadline: .now()+0.35) { [weak self] in
            guard let self, !self.holding, !self.transitioning, !app.isTerminated,
                  NSWorkspace.shared.frontmostApplication?.processIdentifier == getpid() else { return }
            _ = NSRunningApplication(processIdentifier: app.processIdentifier)?.activate(options: [])
        }
    }

    func finish() {
        let interrupted = holding && renderer?.isTerminated == false
        resume(show: false)
        if !interrupted {
            try? FileManager.default.removeItem(at: request.appendingPathExtension("wake"))
        }
    }
}
