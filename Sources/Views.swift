import SwiftUI

// The window: Look (the two colours), Choices (what the cards are set to, and the options for the start script), the
// building blocks (Caption, DotRow, Card, PlayButton, HoldButton ...) and Main, which puts them together.
//
// Adding a card: a stored value in Choices (with keep()), its option in Choices.options, a Card in Main.cards, the option
// itself in run_with_eb_shim.sh. If a preset should set it too: Picks in Presets.swift, Choices.picks and Choices.set.
// @State doesn't compile here (plain swiftc has no SwiftUI macros): use @StateObject with a small class such as Flag.

/// Black on white or white on black. Nothing else.
struct Look: Equatable {
    var white: Bool
    var ink: Color { white ? .black : .white }
    var paper: Color { white ? .white : .black }
}
private struct LookKey: EnvironmentKey { static let defaultValue = Look(white: false) }
extension EnvironmentValues { var look: Look { get { self[LookKey.self] } set { self[LookKey.self] = newValue } } }

/// What the user picked in this window. The densities live in the game's own settings file.
final class Choices: ObservableObject {
    static let sizes = [("720P", "1280x720"), ("900P", "1600x900"), ("1080P", "1920x1080"), ("1440P", "2560x1440")]
    /// How much of the picture's width and height the game draws; FSR or MetalFX makes the rest.
    static let scales = [("OFF", ""), ("67%", "0.67"), ("58%", "0.58"), ("50%", "0.50")]
    private let d: UserDefaults
    /// Off for pictures of the app, so they don't change what the user picked.
    static var remembers = true
    private func keep(_ v: Any, _ key: String) { if Self.remembers { d.set(v, forKey: key) } }
    let store: PresetStore
    private var watch: Any?
    @Published var showFPS: Bool { didSet { keep(showFPS, "showFPS") } }
    @Published var white: Bool { didSet { keep(white, "white") } }
    /// The safe profile leaves everything below as it was picked, for when it is switched off again.
    @Published var safe: Bool { didSet { keep(safe, "safe") } }
    @Published var borderless: Bool { didSet { keep(borderless, "borderless") } }
    @Published var size: Int { didSet { keep(size, "size") } }
    @Published var scale: Int { didSet { keep(scale, "scale"); if scale == 0, frameGen { frameGen = false } } }
    /// Apple's upscaler instead of FSR.
    @Published var metalFX: Bool { didSet { keep(metalFX, "metalFX") } }
    @Published var frameGen: Bool { didSet { keep(frameGen, "frameGen"); if frameGen, scale == 0 { scale = 1 } } }
    @Published var menu: Menu { didSet { keep(menu.rawValue, "menu") } }
    @Published private(set) var crowd = "default"
    @Published private(set) var traffic = "default"
    @Published private(set) var settingsFound = true
    init(store: PresetStore = PresetStore(), defaults d: UserDefaults = .standard) {
        self.store = store; self.d = d
        showFPS = d.object(forKey: "showFPS") as? Bool ?? true
        white = d.bool(forKey: "white"); safe = d.bool(forKey: "safe"); borderless = d.bool(forKey: "borderless"); frameGen = d.bool(forKey: "frameGen"); metalFX = d.object(forKey: "metalFX") == nil && Portable.enabled ? true : d.bool(forKey: "metalFX")
        size = min(max(0, d.integer(forKey: "size")), Self.sizes.count - 1)
        scale = min(max(0, d.object(forKey: "scale") as? Int ?? 1), Self.scales.count - 1)
        menu = Menu(rawValue: d.object(forKey: "menu") as? Int ?? 1) ?? .ethanol
        reload()
        watch = store.objectWillChange.sink { [weak self] _ in self?.objectWillChange.send() }
    }
    func reload() {
        let c = SettingsFile.read("crowd_density"), t = SettingsFile.read("traffic_density")
        settingsFound = c != nil && t != nil
        crowd = c ?? "default"; traffic = t ?? "default"
    }
    func setCrowd(_ v: String) { if v != crowd, !Self.remembers || SettingsFile.write("crowd_density", v) { crowd = v } }
    func setTraffic(_ v: String) { if v != traffic, !Self.remembers || SettingsFile.write("traffic_density", v) { traffic = v } }

    // MARK: presets

    static let safeKey = "safe"
    /// The cards as they are now, whether or not the safe profile covers them.
    var picks: Picks {
        Picks(size: Self.sizes[size].1, upscaler: scale == 0 ? "off" : metalFX ? "metalfx" : "fsr", scale: Self.scales[scale].1, frameGen: frameGen, people: crowd, traffic: traffic).tidy
    }
    private var matching: Preset? { store.all.first { !$0.isSafe && $0.picks.tidy == picks } }
    /// The cards' picks when they are nobody else's, also while the safe profile covers them.
    var own: Picks? { matching == nil ? picks : nil }
    /// The preset the cards add up to, or nil: changing any card away from a preset makes it custom.
    var preset: Preset? { safe ? store.builtIn.first(where: \.isSafe) : matching }
    /// What a run with these settings is remembered under.
    var key: String { safe ? Self.safeKey : picks.key }

    func apply(_ p: Preset) {
        // Safe only covers the cards: what they say stays, so nothing has to be put aside.
        if p.isSafe { safe = true } else { set(p.picks) }
    }
    func set(_ p: Picks) {
        let p = p.tidy
        guard p.known else { return }
        // Own picks are not lost by trying a preset: the list offers them again.
        if matching == nil, p != picks { store.keepCustom(picks) }
        safe = false
        size = Self.sizes.firstIndex { $0.1 == p.size } ?? size
        scale = Self.scales.firstIndex { $0.1 == p.scale } ?? scale
        if p.upscaler != "off" { metalFX = p.upscaler == "metalfx" }
        frameGen = p.frameGen
        setCrowd(p.people); setTraffic(p.traffic)
    }

    /// Online shares the picture controls. Keep the menu and single-player mod flags out.
    var onlineDisplayOptions: [String] {
        var args = ["--size", Self.sizes[size].1, "--scale", scale == 0 ? "1" : Self.scales[scale].1]
        if metalFX { args.append("--metalfx") }
        if borderless { args.append("--borderless") }
        return args
    }

    /// For the start script.
    var options: [String] {
        if safe { return ["--safe-profile"] }
        return ["--native-lit", "--ethanol", borderless ? "--borderless" : "--windowed", "--res", Self.sizes[size].1]
            + (scale == 0 ? ["--no-fsr"] : ["--scale", Self.scales[scale].1] + (metalFX ? ["--metalfx"] : [])) + (frameGen ? ["--fg"] : []) + menu.options
    }
}

final class Flag: ObservableObject { @Published var on = false; @Published var value: CGFloat = 0 }

struct Caption: View {
    let text: String
    var strength = 0.6
    @Environment(\.look) private var look
    var body: some View {
        Text(text.uppercased()).font(.system(size: 11, weight: .medium, design: .monospaced)).kerning(0.8)
            .foregroundStyle(look.ink.opacity(strength)).monospacedDigit().lineLimit(1)
    }
}

/// Lets the window be dragged by everything that isn't a control.
struct DragArea: View {
    static var drawn = true
    var body: some View { if Self.drawn { DragView() } else { Color.clear } }
}
private struct DragView: NSViewRepresentable {
    final class V: NSView { override func mouseDown(with e: NSEvent) { window?.performDrag(with: e) } }
    func makeNSView(context: Context) -> NSView { V() }
    func updateNSView(_ v: NSView, context: Context) {}
}

struct WindowDot: View {
    let name: String, sign: String, action: () -> Void
    @ObservedObject var group: Flag
    @Environment(\.look) private var look
    var body: some View {
        Button(action: action) {
            ZStack {
                Circle().fill(look.ink.opacity(group.on ? 1 : 0.35)).frame(width: 12, height: 12)
                Image(systemName: sign).font(.system(size: 7, weight: .black)).foregroundStyle(look.paper).opacity(group.on ? 1 : 0)
            }.frame(width: 24, height: 28).contentShape(Rectangle())
        }.buttonStyle(.plain).accessibilityLabel(name).help(name)
    }
}

struct TextButton: View {
    let title: String, help: String, action: () -> Void
    @StateObject private var hover = Flag()
    var body: some View {
        Button(action: action) {
            Caption(text: title, strength: hover.on ? 1 : 0.6).padding(.horizontal, 8).frame(height: 32).contentShape(Rectangle())
        }.buttonStyle(Press()).onHover { hover.on = $0 }.help(help)
    }
}

struct Press: ButtonStyle {
    func makeBody(configuration c: Configuration) -> some View {
        c.label.scaleEffect(c.isPressed ? 0.97 : 1).opacity(c.isPressed ? 0.8 : 1).animation(.easeOut(duration: 0.12), value: c.isPressed)
    }
}

/// A row of dots to pick one step from: click, drag or arrow keys through VoiceOver.
struct DotRow: View {
    let steps: Int, at: Int, fill: Bool, name: String, value: String, pick: (Int) -> Void
    @Environment(\.look) private var look
    @StateObject private var hover = Flag()
    var body: some View {
        GeometryReader { geo in
            let w = geo.size.width / CGFloat(steps)
            HStack(spacing: 0) {
                ForEach(0..<steps, id: \.self) { i in
                    let lit = fill ? i <= at : i == at
                    Circle().fill(look.ink.opacity(lit ? 1 : hover.on ? 0.36 : 0.22))
                        .frame(width: i == at ? 14 : lit ? 10 : 6, height: i == at ? 14 : lit ? 10 : 6)
                        .frame(width: w, height: geo.size.height)
                }
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0).onChanged { g in
                let i = min(steps - 1, max(0, Int(g.location.x / w)))
                if i != at { pick(i) }
            })
        }
        .frame(height: 32)
        .animation(.spring(response: 0.25, dampingFraction: 0.7), value: at)
        .onHover { hover.on = $0 }
        .accessibilityElement().accessibilityLabel(name).accessibilityValue(value)
        .accessibilityAdjustableAction { d in
            if d == .increment, at < steps - 1 { pick(at + 1) }
            if d == .decrement, at > 0 { pick(at - 1) }
        }
    }
}

/// A card's title that is a choice of its own: the picked name is bright, the other one a click away.
struct TitleSwitch: View {
    let names: [String], at: Int?, pick: (Int) -> Void
    var body: some View {
        HStack(spacing: 0) {
            ForEach(names.indices, id: \.self) { i in
                if i > 0 { Caption(text: "/", strength: 0.3).padding(.horizontal, 6).accessibilityHidden(true) }
                TitleOption(name: names[i], on: i == at) { pick(i) }
            }
        }
    }
}
private struct TitleOption: View {
    let name: String, on: Bool, action: () -> Void
    @StateObject private var hover = Flag()
    var body: some View {
        Button(action: action) {
            // The click area reaches past the small letters without moving them.
            Caption(text: name, strength: on ? 1 : hover.on ? 0.6 : 0.35).padding(.vertical, 10).padding(.horizontal, 4).contentShape(Rectangle())
        }.buttonStyle(Press()).padding(.vertical, -10).padding(.horizontal, -4).onHover { hover.on = $0 }
            .accessibilityAddTraits(on ? .isSelected : [])
    }
}

struct Card: View {
    var names: TitleSwitch? = nil
    let title: String, value: String, steps: Int, at: Int, fill: Bool, pick: (Int) -> Void
    @Environment(\.look) private var look
    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            if let names { names } else { Caption(text: title) }
            Spacer(minLength: 12)
            DotText(text: value).foregroundStyle(look.ink).id(value).transition(.opacity)
            Spacer(minLength: 12)
            // The first dot lines up with the text above it.
            DotRow(steps: steps, at: at, fill: fill, name: title, value: value, pick: pick)
                .frame(width: steps < 5 ? CGFloat(steps) * 28 : nil).padding(.leading, steps < 5 ? -7 : -4).padding(.bottom, -8)
        }
        .padding(16).frame(maxWidth: .infinity, alignment: .leading).frame(height: 124)
        .background(RoundedRectangle(cornerRadius: 24, style: .continuous).fill(look.ink.opacity(0.08)))
        .animation(.easeOut(duration: 0.15), value: value)
    }
}

struct PlayButton: View {
    let title: String
    /// Return starts the game, but not while a name is being typed.
    var keys = true
    let action: () -> Void
    @Environment(\.look) private var look
    @StateObject private var hover = Flag()
    var body: some View {
        Button(action: action) {
            DotText(text: title).foregroundStyle(look.paper).frame(maxWidth: .infinity).frame(height: 64)
                .background(Capsule(style: .circular).fill(look.ink.opacity(hover.on ? 0.86 : 1)))
                .contentShape(Capsule(style: .circular))
        }.buttonStyle(Press()).onHover { hover.on = $0 }.keyboardShortcut(keys ? .defaultAction : nil)
    }
}

/// Quitting throws away what the game hasn't saved, so it takes a held press.
struct HoldButton: View {
    let title: String, done: () -> Void
    @Environment(\.look) private var look
    @StateObject private var press = Flag()
    static let seconds = 0.9
    var body: some View {
        ZStack {
            Capsule(style: .circular).strokeBorder(look.ink.opacity(0.4), lineWidth: 1.5)
            DotText(text: title).foregroundStyle(look.ink)
            GeometryReader { g in
                ZStack {
                    Capsule(style: .circular).fill(look.ink)
                    DotText(text: title).foregroundStyle(look.paper)
                }
                .mask(alignment: .leading) { Rectangle().frame(width: g.size.width * press.value) }
            }
        }
        .frame(height: 64).contentShape(Capsule(style: .circular))
        .onLongPressGesture(minimumDuration: Self.seconds, maximumDistance: 60) { done() } onPressingChanged: { down in
            withAnimation(down ? .linear(duration: Self.seconds) : .easeOut(duration: 0.2)) { press.value = down ? 1 : 0 }
        }
        .accessibilityElement().accessibilityLabel("Quit the game").accessibilityAddTraits(.isButton).accessibilityAction { done() }
    }
}

struct Locked: ViewModifier {
    let on: Bool
    func body(content: Content) -> some View { content.opacity(on ? 0.35 : 1).allowsHitTesting(!on).disabled(on).animation(.easeOut(duration: 0.15), value: on) }
}

struct Main: View {
    @ObservedObject var game: Game
    @ObservedObject var choices: Choices
    @ObservedObject var matrix: Matrix
    @StateObject private var dots = Flag()
    @ObservedObject var panel = PresetPanel()
    static let size = CGSize(width: 880, height: 676)

    private var look: Look { Look(white: choices.white) }

    var body: some View {
        VStack(spacing: 0) {
            header
            MatrixView(matrix: matrix, ink: look.ink).overlay(DragArea())
                .accessibilityElement().accessibilityLabel(spoken)
            captions.frame(height: 24).padding(.horizontal, 24).padding(.top, 8)
            Spacer(minLength: 0)
            cards.padding(.horizontal, 24).modifier(Locked(on: game.busy))
            bottom.padding(.horizontal, 24).padding(.top, 16).padding(.bottom, 24)
        }
        .frame(width: Self.size.width, height: Self.size.height)
        .overlay(alignment: .topLeading) { if panel.open { presets.transition(.opacity) } }
        .animation(.easeOut(duration: 0.12), value: panel.open)
        .background(look.paper)
        .environment(\.look, look)
        .animation(.easeOut(duration: 0.2), value: game.phase)
        .ignoresSafeArea()
        .onAppear { show(false) }
        .onChange(of: game.phase) { _, _ in
            show(true)
            panel.open = false
            if !game.busy { choices.reload() }  // the densities can be changed in the game too
        }
        .onChange(of: game.shaderStatus != nil) { _, _ in show(true) }
        .onChange(of: game.suspended) { _, _ in show(true) }
        .onChange(of: game.fps == nil) { _, _ in show(true) }
        .onChange(of: game.history) { _, _ in show(true) }
    }

    func show(_ animated: Bool) { matrix.set(scene, animated: animated) }

    private var storyRunning: Bool { game.phase == .running && !game.communityRun }
    private var storyPaused: Bool { storyRunning && game.suspended }

    private var scene: Scene {
        if storyPaused { return .word("PAUSED", energy: 0.1) }
        if game.shaderStatus != nil { return .word("SHADERS", energy: 0.45) }
        switch game.phase {
        case .ready: return .word("ETHANOL", energy: 0.35)
        case .starting: return .word("STARTING", energy: 1)
        case .stopping: return .word("CLOSING", energy: 0.1)
        case .failed: return .word("STOPPED", energy: 0)
        case .running where game.fps == nil && storyRunning: return .word("RESUMING", energy: 0.45)
        case .running: return .speed(game.fps ?? 0, game.history)
        }
    }
    private var spoken: String {
        if case .speed(let f, _) = scene { return "\(f) frames per second" }
        if case .word(let w, _) = scene { return w.capitalized }
        return ""
    }

    private var header: some View {
        HStack(spacing: 0) {
            HStack(spacing: 0) {
                WindowDot(name: "Close", sign: "xmark", action: { NSApp.keyWindow?.close() }, group: dots)
                WindowDot(name: "Minimize", sign: "minus", action: { NSApp.keyWindow?.miniaturize(nil) }, group: dots)
            }.onHover { dots.on = $0 }
            DragArea()
            CopyPromptButton { SetupPrompt.current() }
            TextButton(title: choices.showFPS ? "FPS On" : "FPS Off", help: "Toggle the in-game Ethanol frame counter (⌘4)") {
                choices.showFPS.toggle()
            }.keyboardShortcut("4", modifiers: .command)
            TextButton(title: "Online", help: "Choose VI:MP or FasterMP (⌘3)") {
                (NSApp.delegate as? AppDelegate)?.openOnline()
            }
            if Portable.enabled {
                TextButton(title: game.liveReplay == nil ? "Missions" : "Switch", help: "Choose another mission or cutscene (⌘7 in Ethanol or F9 in the game)") {
                    panel.open = false
                    (NSApp.delegate as? AppDelegate)?.openMissions()
                }.disabled(game.busy && game.liveReplay == nil)
            }
            TextButton(title: "Game files", help: Portable.enabled ? "Browse archives and launch missions (⌘2)" : "Browse archives, play source media and inspect game code (⌘2)") {
                (NSApp.delegate as? AppDelegate)?.openFiles()
            }
            if Portable.enabled {
                TextButton(title: "Setup", help: "Connect game files and install Online (⌘,)") { (NSApp.delegate as? AppDelegate)?.openSetup() }.disabled(game.busy)
            } else {
            TextButton(title: "Logs", help: "Show the log files in Finder") { NSWorkspace.shared.activateFileViewerSelecting([Places.logs]) }
            }
            TextButton(title: "Settings", help: "Open the game's settings file") { NSWorkspace.shared.open(Places.settings) }.disabled(game.busy && game.openingRun)
            TextButton(title: look.white ? "Black" : "White", help: "Swap black and white") { choices.white.toggle() }
        }
        .padding(.leading, 18).padding(.trailing, 16).frame(height: 48)
    }

    private var captions: some View {
        HStack(spacing: 24) {
            if game.busy && game.openingRun, let notice = game.replayNotice, game.shaderStatus == nil, game.phase != .stopping {
                Caption(text: notice, strength: 1)
            } else if storyRunning, let notice = game.resumeNotice, !notice.isEmpty {
                Caption(text: storyPaused ? "Story · Held in memory" : "Quick Resume", strength: 1)
                    .fixedSize()
                Text(verbatim: notice)
                    .font(.system(size: 11, weight: .medium, design: .monospaced))
                    .foregroundStyle(look.ink.opacity(0.82))
                    .lineLimit(2).minimumScaleFactor(0.85)
                    .frame(maxWidth: .infinity, alignment: .leading).help(notice)
            } else {
                Caption(text: left, strength: 1)
                if let m = middle { Caption(text: m) }
                Spacer()
                Caption(text: "Mac \(heat)")
            }
        }
    }
    private var left: String {
        if storyPaused { return "Story · Held in memory" }
        if let shaders = game.shaderStatus { return shaders.heading }
        switch game.phase {
        case .ready: return game.needsSetup ? "GTA VI  ·  Setup required" : "GTA VI  ·  Ready"
        case .starting: return game.openingRun ? "Starting prologue" : game.fasterRun ? "Starting FasterMP" : "Starting"
        case .stopping: return "Closing"
        case .running where game.fps == nil && storyRunning: return "Story · Waiting for a fresh frame reading"
        case .running: return game.openingRun ? "Prologue · Separate saves" : game.fasterRun ? game.fasterStatus : "Frames per second"
        case .failed(let why): return why
        }
    }
    private var middle: String? {
        if storyPaused { return "Resume to keep playing · Save in game before quitting" }
        if let shaders = game.shaderStatus {
            return (shaders.count.map { "\($0) in queue  ·  " } ?? "") + shaders.time(game.clock)
        }
        switch game.phase {
        case .ready where choices.safe: return "Safe mode · Optional mods off"
        case .ready: return game.last.map { "Last run \(String(format: "%.1f", $0.fps)) FPS, \($0.minutes) min" }
        case .running:
            let m = Int(game.clock.timeIntervalSince(game.since ?? game.clock) / 60)
            let frameTime = game.p95ms.map { "P95 \(String(format: "%.1f", $0)) ms, " } ?? ""
            return (game.average.map { "Average \(String(format: "%.1f", $0)), " } ?? "") + frameTime + "\(m) min"
        default: return nil
        }
    }
    private var heat: String {
        switch game.heat { case .nominal: return "cool"; case .fair: return "warm"; case .serious: return "hot"; default: return "very hot" }
    }

    private var cards: some View {
        let c = choices, safe = c.safe
        return VStack(spacing: 12) {
            HStack(spacing: 12) {
                PresetCard(name: c.preset?.name ?? (safe ? "SAFE" : "CUSTOM"), foot: speed, open: panel.open) { c.reload(); c.store.reload(); panel.open.toggle() }
                    .help("Ready-made settings and how fast they run. Change a card after that to make your own.")
                Group {
                    Card(title: "Picture", value: !safe && c.borderless ? "FULL" : "WINDOW", steps: 2, at: !safe && c.borderless ? 1 : 0, fill: false) { c.borderless = $0 == 1 }
                    Card(title: "Resolution", value: Choices.sizes[safe ? 0 : c.size].0, steps: Choices.sizes.count, at: safe ? 0 : c.size, fill: true) { c.size = $0 }
                    // Off means the game's own upscaler, so neither name is lit. Picking a name turns upscaling back on.
                    Card(names: TitleSwitch(names: ["FSR", "MetalFX"], at: safe ? 0 : c.scale == 0 ? nil : c.metalFX ? 1 : 0) { c.metalFX = $0 == 1; if c.scale == 0 { c.scale = 1 } },
                         title: "Upscaling", value: Choices.scales[safe ? 1 : c.scale].0, steps: Choices.scales.count, at: safe ? 1 : c.scale, fill: false) { c.scale = $0 }
                        .help("How much of the picture the game draws itself. FSR (AMD) or MetalFX (Apple) makes the rest. Off uses the game's own upscaling.")
                }.modifier(Locked(on: safe))
            }
            HStack(spacing: 12) {
                Card(title: "Frame generation", value: !safe && c.frameGen ? "2X" : "OFF", steps: 2, at: !safe && c.frameGen ? 1 : 0, fill: false) { c.frameGen = $0 == 1 }
                    .help("Adds a made-up picture between every two real ones. Needs FSR or MetalFX.")
                density("People", safe ? "default" : c.crowd, c.setCrowd)
                density("Traffic", safe ? "default" : c.traffic, c.setTraffic)
                Card(title: "Menu", value: safe ? "OFF" : c.menu.name, steps: Portable.enabled ? 2 : 3, at: safe ? 0 : c.menu.rawValue, fill: false) { c.menu = Menu(rawValue: $0) ?? .off }
                    .help("Single-player only. Open Ethanol or Funny Menu with M or F4. Online keeps both off.")
            }.modifier(Locked(on: safe))
        }
    }
    /// The list lies over the cards, its lower edge in line with theirs. A click anywhere else closes it.
    private var presets: some View {
        ZStack(alignment: .bottomLeading) {
            Color.black.opacity(0.001).contentShape(Rectangle()).onTapGesture { panel.open = false }.accessibilityHidden(true)
            Button("") { if panel.typing { panel.typing = false } else { panel.open = false } }.keyboardShortcut(.cancelAction).opacity(0).accessibilityHidden(true)
            PresetList(choices: choices, store: choices.store, panel: panel).padding(.leading, 24).padding(.bottom, 104)
        }
    }
    /// The speed under the preset's name: measured, or the user's own last run with these settings.
    private var speed: String {
        if let s = choices.preset?.speed { return "\(Int(s.sprinting.rounded())) FPS sprinting" }
        if let r = choices.store.run(choices.key) { return "\(Int(r.fps.rounded())) FPS last run" }
        return "Not measured"
    }
    private func density(_ title: String, _ value: String, _ set: @escaping (String) -> Void) -> some View {
        let s = SettingsFile.steps
        return Card(title: title, value: value == "default" ? "100%" : value, steps: s.count, at: s.firstIndex(of: value) ?? s.count - 1, fill: true) { set(s[$0]) }
            .modifier(Locked(on: !choices.settingsFound))
    }

    private var quickResume: some View {
        let enabled = storyPaused || game.canSuspend
        let title = storyPaused ? "Resume" : "Suspend"
        let hint = storyPaused ? "Resume Story from memory." : "Pause Story and hide the game window. Your session stays in memory."
        return Button(action: game.toggleSuspend) {
            HStack(spacing: 16) {
                Image(systemName: storyPaused ? "play.fill" : "pause.fill")
                    .font(.system(size: 17, weight: .semibold))
                DotText(text: title.uppercased())
                Text("⌘⇧R").font(.system(size: 12, weight: .semibold, design: .monospaced))
                    .padding(.horizontal, 9).frame(height: 25)
                    .background(look.paper.opacity(0.13), in: Capsule())
            }
            .foregroundStyle(look.paper)
            .frame(maxWidth: .infinity).frame(height: 64)
            .background(look.ink, in: Capsule()).contentShape(Capsule())
        }
        .buttonStyle(Press())
        .accessibilityLabel("\(title) Story")
        .accessibilityHint(hint)
        .help(enabled ? "\(hint) Use ⌘⇧R when Ethanol is in front." : "Quick Resume is unavailable for this session.")
        .disabled(!enabled).opacity(enabled ? 1 : 0.35)
    }

    @ViewBuilder private var bottom: some View {
        switch game.phase {
        case .ready: PlayButton(title: game.needsSetup ? "SETUP" : "PLAY STORY", keys: !panel.open, action: play)
        case .failed where game.openingRun && !game.needsSetup:
            PlayButton(title: "MISSIONS", keys: !panel.open) {
                (NSApp.delegate as? AppDelegate)?.openMissions()
            }
        case .failed where game.fasterRun && !game.needsSetup:
            PlayButton(title: "FASTERMP", keys: !panel.open) {
                panel.open = false
                (NSApp.delegate as? AppDelegate)?.openFaster()
            }
        case .failed:
            PlayButton(title: game.needsSetup ? "SETUP" : "TRY AGAIN", keys: !panel.open, action: play)
        case .running where !game.communityRun && !game.openingRun:
            HStack(spacing: 12) {
                quickResume
                HoldButton(title: "HOLD TO QUIT", done: game.stop)
            }
        case .starting, .running: HoldButton(title: "HOLD TO QUIT", done: game.stop)
        case .stopping: HoldButton(title: "CLOSING", done: {}).opacity(0.35).allowsHitTesting(false)
        }
    }

    private func play() { panel.open = false; game.start(choices.options, key: choices.key) }
}
