import AppKit
import Combine
import notify
import SwiftUI

/// The app icon's dotted drop, drawn at the same scale as the digits.
struct FPSBadge: View {
    let value: Int
    static let size = CGSize(width: 78, height: 26)
    var body: some View {
        HStack(spacing: 5) {
            Canvas { context, size in
                let pitch = size.height / 11
                for (y, row) in Pictures.drop.enumerated() {
                    for (x, mark) in row.enumerated() where mark == "#" {
                        let dot = CGRect(x: CGFloat(x-2)*pitch, y: CGFloat(y)*pitch, width: pitch, height: pitch)
                        context.fill(Path(ellipseIn: dot.insetBy(dx: 0.1, dy: 0.1)), with: .color(.white.opacity(0.82)))
                    }
                }
            }.frame(width: 12, height: 14)
            Text(String(value)).font(.system(size: 14, weight: .semibold, design: .rounded))
                .monospacedDigit().frame(width: 25).minimumScaleFactor(0.80).lineLimit(1)
            Text("FPS").font(.system(size: 9, weight: .medium, design: .monospaced))
                .kerning(0.4).opacity(0.72)
        }
        .foregroundStyle(.white).frame(width: Self.size.width, height: Self.size.height)
        .background(.black.opacity(0.54), in: Capsule())
        .overlay(Capsule().strokeBorder(.white.opacity(0.12), lineWidth: 0.5))
        .accessibilityElement(children: .ignore).accessibilityLabel("Ethanol, \(value) frames per second")
    }
}

// The game window publishes only a time and frame rate on a local per-user,
// per-renderer token. Never expose the diagnostic text in the window title.
final class RendererRate {
    let pid: pid_t
    private var token: Int32 = -1
    init?(pid: pid_t) {
        self.pid = pid
        let key = "user.uid.\(getuid()).org.ethanol.fps.\(pid)"
        guard notify_register_check(key, &token) == NOTIFY_STATUS_OK else { return nil }
    }
    deinit { if token >= 0 { notify_cancel(token) } }

    static func decode(_ state: UInt64, uptime: TimeInterval) -> Int? {
        let age = uptime - Double(state >> 10) / 1000
        let rate = Int(state & 1023)
        guard state >> 10 != 0, (0...3).contains(age), rate <= 999 else { return nil }
        return rate
    }

    var current: Int? {
        var state: UInt64 = 0
        guard notify_get_state(token, &state) == NOTIFY_STATUS_OK else { return nil }
        return Self.decode(state, uptime: ProcessInfo.processInfo.systemUptime)
    }
}

enum FPSMeter {
    // Older engines may still include a short sample in the window title.
    // Match only the renderer suffix on a window already matched to the log's owner.
    static func rate(_ title: String?) -> Int? {
        guard let title, let prefix = title.range(of: " | VODKA ", options: .backwards) else { return nil }
        let fields = title[prefix.upperBound...].split(separator: " ")
        guard fields.count == 6, fields[1] == "fps", fields[3] == "ms/frame", fields[5] == "draws/frame",
              let fps = Int(fields[0]), (0...999).contains(fps),
              let ms = Double(fields[2]), ms.isFinite, ms > 0, Int(fields[4]) != nil else { return nil }
        return fps
    }

    static func value(title: String?, sample: Reading?, now: Date, live: Int? = nil) -> Int? {
        // A window can keep its last title if rendering stalls.
        guard let sample, (-1...12).contains(now.timeIntervalSince(sample.time)),
              sample.fps.isFinite, (0...999).contains(sample.fps) else { return nil }
        return live ?? rate(title) ?? Int(sample.fps.rounded())
    }

    static func frame(in game: CGRect, on screen: CGRect, safeTop: CGFloat) -> CGRect? {
        let area = game.intersection(screen)
        guard area.width >= 300, area.height >= 170 else { return nil }
        let size = FPSBadge.size
        let top = min(area.maxY - (game.height >= screen.height - 1 ? 0 : 28), screen.maxY - safeTop)
        return CGRect(x: floor(area.maxX - size.width - 16), y: floor(top - size.height - 14),
                      width: size.width, height: size.height)
    }
}

private struct MountedBanner: View {
    let banner: ShaderBanner
    let size: CGSize
    var body: some View {
        banner.scaleEffect(size.width / ShaderBanner.size.width)
            .frame(width: size.width, height: size.height)
    }
}

/// Both Mac panels share the active game window lookup. They never take focus or clicks.
final class FPSPanel {
    private let game: Game, choices: Choices
    private let panel: NSPanel, shaderPanel: NSPanel
    private var shaderView: NSHostingView<MountedBanner>?
    private let view = NSHostingView(rootView: FPSBadge(value: 0))
    private var bag = Set<AnyCancellable>()
    private var timer: Timer?
    private var checking = false
    private var owner: pid_t?
    private var trackedLog: URL?
    private var displayed: Int?
    private var meter: RendererRate?

    private static func makePanel(_ title: String, size: CGSize) -> NSPanel {
        let panel = NSPanel(contentRect: CGRect(origin: .zero, size: size),
                        styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        panel.title = title
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = false
        panel.isReleasedWhenClosed = false
        panel.hidesOnDeactivate = false
        panel.ignoresMouseEvents = true
        panel.level = .floating
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
        panel.animationBehavior = .none
        return panel
    }

    init(game: Game, choices: Choices) {
        self.game = game
        self.choices = choices
        panel = Self.makePanel("Ethanol FPS", size: FPSBadge.size)
        shaderPanel = Self.makePanel("Ethanol Shaders", size: ShaderBanner.size)
        view.sizingOptions = []
        panel.contentView = view
        game.$phase.combineLatest(choices.$showFPS, game.$shaderStatus, choices.$white)
            .receive(on: DispatchQueue.main)
            .sink { [weak self] _ in self?.follow() }.store(in: &bag)
        game.$suspended.receive(on: DispatchQueue.main).sink { [weak self] _ in self?.follow() }.store(in: &bag)
        let notifications = NSWorkspace.shared.notificationCenter
        for name in [NSWorkspace.didActivateApplicationNotification, NSWorkspace.activeSpaceDidChangeNotification] {
            notifications.publisher(for: name).receive(on: DispatchQueue.main).sink { [weak self] _ in
                guard let self, self.timer != nil else { return }
                self.hide()
                self.refresh()
            }.store(in: &bag)
        }
    }

    private func hide() {
        if panel.isVisible { panel.orderOut(nil) }
        if shaderPanel.isVisible { shaderPanel.orderOut(nil) }
    }

    private func follow() {
        let showMeter = choices.showFPS && game.phase == .running
        if !showMeter && panel.isVisible { panel.orderOut(nil) }
        if game.shaderStatus == nil && shaderPanel.isVisible { shaderPanel.orderOut(nil) }
        guard !game.suspended, game.phase == .starting || game.phase == .running, showMeter || game.shaderStatus != nil else {
            timer?.invalidate()
            timer = nil
            meter = nil
            owner = nil
            trackedLog = nil
            hide()
            return
        }
        guard timer == nil else { refresh(); return }
        let t = Timer(timeInterval: 1, repeats: true) { [weak self] _ in self?.refresh() }
        t.tolerance = 0.12
        RunLoop.main.add(t, forMode: .common)
        timer = t
        refresh()
    }

    private static func window(_ pid: pid_t) -> (CGRect, String?)? {
        let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                                kCGNullWindowID) as? [[String:Any]] ?? []
        var best: (CGRect, String?)?
        for w in windows {
            guard w[kCGWindowOwnerPID as String] as? pid_t == pid,
                  let bounds = w[kCGWindowBounds as String] as? NSDictionary,
                  let rect = CGRect(dictionaryRepresentation: bounds),
                  rect.width >= 480, rect.height >= 270 else { continue }
            if let (prior, _) = best, prior.width * prior.height >= rect.width * rect.height { continue }
            best = (rect, w[kCGWindowName as String] as? String)
        }
        return best
    }

    private func refresh() {
        guard !checking else { return }
        guard let log = game.rendererLog, let front = NSWorkspace.shared.frontmostApplication?.processIdentifier
        else { hide(); return }
        if trackedLog != log { owner = nil; meter = nil; trackedLog = log }
        let known = owner
        if let known, known != front { hide(); return }
        checking = true
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let pid = known ?? OnlinePresentation.owner(of: log)
            let target = pid == front ? Self.window(front) : nil
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.checking = false
                guard self.timer != nil, self.game.rendererLog == log, self.trackedLog == log else { return }
                self.owner = pid
                if let pid, self.meter?.pid != pid { self.meter = RendererRate(pid: pid) }
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
                      let (bounds, title) = target, let high = NSScreen.screens.first?.frame.maxY
                else { self.hide(); return }
                let rect = CGRect(x: bounds.minX, y: high - bounds.maxY, width: bounds.width, height: bounds.height)
                let screen = NSScreen.screens.max { a, b in
                    let l = rect.intersection(a.frame), r = rect.intersection(b.frame)
                    return l.width * l.height < r.width * r.height
                }
                guard let screen else { self.hide(); return }
                let now = Date()
                self.showShaderStatus(in: rect, screen: screen, now: now)
                guard self.choices.showFPS, self.game.phase == .running,
                      let fps = FPSMeter.value(title: title, sample: self.game.latestReading, now: now, live: self.meter?.current),
                      let frame = FPSMeter.frame(in: rect, on: screen.frame, safeTop: screen.safeAreaInsets.top)
                else { if self.panel.isVisible { self.panel.orderOut(nil) }; return }
                if self.displayed != fps {
                    self.displayed = fps
                    self.view.rootView = FPSBadge(value: fps)
                }
                if self.panel.frame != frame { self.panel.setFrame(frame, display: false) }
                if !self.panel.isVisible { self.panel.orderFrontRegardless() }
            }
        }
    }

    private func showShaderStatus(in gameRect: CGRect, screen: NSScreen, now: Date) {
        guard let status = game.shaderStatus,
              let frame = ShaderBanner.frame(in: gameRect, on: screen.frame, safeTop: screen.safeAreaInsets.top)
        else { if shaderPanel.isVisible { shaderPanel.orderOut(nil) }; return }
        let root = MountedBanner(banner: ShaderBanner(status: status, now: now, white: choices.white), size: frame.size)
        if let shaderView {
            shaderView.rootView = root
        } else {
            let host = NSHostingView(rootView: root)
            host.sizingOptions = []
            shaderPanel.contentView = host
            shaderView = host
        }
        if shaderPanel.frame != frame { shaderPanel.setFrame(frame, display: false) }
        if !shaderPanel.isVisible { shaderPanel.orderFrontRegardless() }
    }
}
