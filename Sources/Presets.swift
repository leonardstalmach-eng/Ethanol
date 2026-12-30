import SwiftUI

// Presets: what one is, where they are kept, and the dropdown that shows them with their speed.
//
// Built-in presets come from ethanol/app/presets.json in the layer folder (a copy sits in the app as a fallback), so
// they can be changed without building the app again. The user's own ones, their last custom picks and the speed of their
// own runs are in <state folder>/ethanol-presets.json, which only this app writes.

/// The picks a preset sets. Picture (window or full) and Menu are left out on purpose: they stay as the user has them.
struct Picks: Codable, Equatable {
    var size: String        // one of Choices.sizes, "1280x720"
    var upscaler: String    // "off", "fsr" or "metalfx"
    var scale: String       // one of Choices.scales, "0.67"; "" when the upscaler is off
    var frameGen: Bool
    var people: String      // one of SettingsFile.steps; "default" is 100%
    var traffic: String

    /// The same picks always read the same, so two of them can be compared.
    var tidy: Picks {
        var p = self
        if upscaler == "off" || scale.isEmpty { p.upscaler = "off"; p.scale = ""; p.frameGen = false }
        if people == "100%" { p.people = "default" }
        if traffic == "100%" { p.traffic = "default" }
        return p
    }
    var known: Bool {
        let p = tidy
        return Choices.sizes.contains { $0.1 == p.size } && ["off", "fsr", "metalfx"].contains(p.upscaler) && Choices.scales.contains { $0.1 == p.scale }
            && [p.people, p.traffic].allSatisfy { SettingsFile.allowed.contains($0) }
    }
    /// Runs are remembered under this.
    var key: String { let p = tidy; return "\(p.size) \(p.upscaler) \(p.scale) \(p.frameGen ? "2x" : "1x") \(p.people) \(p.traffic)" }

    /// "720P  METALFX 67%  2X  CROWD 50%"
    var line: String {
        let p = tidy
        func percent(_ v: String) -> String { v == "default" ? "100%" : v }
        let size = Choices.sizes.first { $0.1 == p.size }?.0 ?? p.size, scale = Choices.scales.first { $0.1 == p.scale }?.0 ?? ""
        return ([size, p.upscaler == "off" ? "NO UPSCALER" : "\(p.upscaler.uppercased()) \(scale)"] + (p.frameGen ? ["2X"] : [])
            + (p.people == p.traffic ? ["CROWD \(percent(p.people))"] : ["PEOPLE \(percent(p.people))", "CARS \(percent(p.traffic))"])).joined(separator: "  ")
    }
}

/// In an extension, so the memberwise init stays. A new part of Picks gets a line here with a value that means "as before":
/// without it every own preset, the custom picks and the speeds in ethanol-presets.json would count as unreadable.
extension Picks {
    init(from d: Decoder) throws {
        let c = try d.container(keyedBy: CodingKeys.self)
        func text(_ k: CodingKeys, _ or: String) throws -> String { try c.decodeIfPresent(String.self, forKey: k) ?? or }
        self.init(size: try text(.size, ""), upscaler: try text(.upscaler, "off"), scale: try text(.scale, ""), frameGen: try c.decodeIfPresent(Bool.self, forKey: .frameGen) ?? false,
                  people: try text(.people, "default"), traffic: try text(.traffic, "default"))
    }
}

/// New parts here must be optional, for the same reason.
struct Preset: Codable, Equatable, Identifiable {
    /// Real frames per second, without the made-up ones of frame generation. `lowest` is the slowest five seconds of sprinting.
    struct Speed: Codable, Equatable { var standing: Double, sprinting: Double, lowest: Double }
    static let longest = 7  // more letters don't fit the card
    var id: String
    var name: String
    var about: String?
    /// The fallback start (--safe-profile): fixed picks, everything else locked.
    var safe: Bool?
    var picks: Picks
    var speed: Speed?
    var isSafe: Bool { safe == true }
    var valid: Bool { !id.isEmpty && name == Preset.clean(name) && !name.isEmpty && picks.known }

    /// Only what the dot font can show, in capitals and short enough.
    static func clean(_ s: String) -> String { String(s.uppercased().filter(DotFont.has).prefix(longest)) }
}

/// Reads and keeps the presets. `live` false: sample data, nothing is written (for pictures of the app).
final class PresetStore: ObservableObject {
    struct Run: Codable, Equatable { var fps: Double, minutes: Int }
    private struct BuiltIn: Codable { var measured: String?; var presets: [Preset] }
    /// Every part may be missing: a file written by an older version must stay readable. Keep it that way for new parts.
    private struct Own: Codable {
        var presets: [Preset] = [], custom: Picks?, runs: [String: Run] = [:]
        init(presets: [Preset] = [], custom: Picks? = nil, runs: [String: Run] = [:]) { self.presets = presets; self.custom = custom; self.runs = runs }
        init(from d: Decoder) throws {
            let c = try d.container(keyedBy: CodingKeys.self)
            presets = try c.decodeIfPresent([Preset].self, forKey: .presets) ?? []
            custom = try c.decodeIfPresent(Picks.self, forKey: .custom)
            runs = try c.decodeIfPresent([String: Run].self, forKey: .runs) ?? [:]
        }
    }

    @Published private(set) var builtIn: [Preset] = []
    @Published private var own = Own()
    /// The file is there but could be neither read nor put aside, so it must not be written over.
    private var blocked = false
    private(set) var measured = ""
    let live: Bool

    var all: [Preset] { builtIn + mine }
    /// Ones this version can't set stay in the file, they just aren't offered.
    var mine: [Preset] { own.presets.filter(\.valid) }
    var custom: Picks? { own.custom }

    static var shippedFile: URL { Places.layer.appendingPathComponent("ethanol/app/presets.json") }
    static var ownFile: URL { Places.state.appendingPathComponent("ethanol-presets.json") }

    init(live: Bool = true) { self.live = live; reload() }

    func reload() {
        for u in [Self.shippedFile, Bundle.main.url(forResource: "presets", withExtension: "json")].compactMap({ $0 }) {
            guard let d = try? Data(contentsOf: u) else { continue }
            do {
                let f = try JSONDecoder().decode(BuiltIn.self, from: d)
                let bad = f.presets.filter { !$0.valid }.map(\.id)
                if !bad.isEmpty { NSLog("Ethanol: left out unusable presets %@ in %@", bad.joined(separator: ", "), u.path) }
                builtIn = f.presets.filter(\.valid); measured = f.measured ?? ""
                break
            } catch { NSLog("Ethanol: %@ can't be read: %@", u.path, "\(error)") }
        }
        guard live, let d = try? Data(contentsOf: Self.ownFile) else { return }
        do { own = try JSONDecoder().decode(Own.self, from: d) } catch {
            // Never write over something that couldn't be read.
            let aside = Self.ownFile.deletingPathExtension().appendingPathExtension("unreadable-\(Int(Date().timeIntervalSince1970)).json")
            blocked = (try? FileManager.default.moveItem(at: Self.ownFile, to: aside)) == nil
            NSLog("Ethanol: own presets couldn't be read, kept as %@", (blocked ? Self.ownFile : aside).path)
        }
    }
    private func write() {
        guard live, !blocked else { return }
        let e = JSONEncoder(); e.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        try? FileManager.default.createDirectory(at: Places.state, withIntermediateDirectories: true)
        do { try e.encode(own).write(to: Self.ownFile, options: .atomic) } catch { NSLog("Ethanol: own presets couldn't be saved: %@", "\(error)") }
    }

    func taken(_ name: String) -> Bool { builtIn.contains { $0.name == name } || name == "CUSTOM" }
    func has(_ name: String) -> Bool { own.presets.contains { $0.name == name } }
    /// Saving under a name that is there already changes that preset.
    @discardableResult func save(_ name: String, _ p: Picks) -> Bool {
        let n = Preset.clean(name).trimmingCharacters(in: .whitespaces)
        guard !n.isEmpty, !taken(n), p.known else { return false }
        if let i = own.presets.firstIndex(where: { $0.name == n }) { own.presets[i].picks = p.tidy } else { own.presets.append(Preset(id: "own-\(n)", name: n, picks: p.tidy)) }
        write()
        return true
    }
    func delete(_ p: Preset) { own.presets.removeAll { $0.id == p.id }; write() }
    func keepCustom(_ p: Picks) { if own.custom != p.tidy { own.custom = p.tidy; write() } }

    func run(_ key: String) -> Run? { own.runs[key] }
    func ran(_ key: String, fps: Double, minutes: Int) { guard !key.isEmpty else { return }; own.runs[key] = Run(fps: (fps * 10).rounded() / 10, minutes: minutes); write() }

    /// For pictures of the app.
    func pretend(own p: [Preset], runs: [String: Run], custom: Picks?) { own = Own(presets: p, custom: custom, runs: runs) }
}

// MARK: - The card and its dropdown

/// What the dropdown is doing right now.
final class PresetPanel: ObservableObject {
    @Published var open = false { didSet { if !open { typing = false; deleting = nil } } }
    @Published var typing = false { didSet { if typing { name = "" } } }
    @Published var name = ""
    @Published var deleting: String?
}

/// Looks like the other cards, but opens the list instead of having dots.
struct PresetCard: View {
    let name: String, foot: String, open: Bool, action: () -> Void
    @Environment(\.look) private var look
    @StateObject private var hover = Flag()
    var body: some View {
        Button(action: action) {
            VStack(alignment: .leading, spacing: 0) {
                Caption(text: "Preset")
                Spacer(minLength: 12)
                DotText(text: name).foregroundStyle(look.ink).id(name).transition(.opacity)
                Spacer(minLength: 12)
                HStack(spacing: 0) {
                    Caption(text: foot)
                    Spacer(minLength: 4)
                    Image(systemName: "chevron.down").font(.system(size: 11, weight: .bold)).foregroundStyle(look.ink.opacity(hover.on || open ? 1 : 0.6)).rotationEffect(.degrees(open ? 180 : 0))
                }.frame(height: 24)
            }
            .padding(16).frame(maxWidth: .infinity, alignment: .leading).frame(height: 124)
            .background(RoundedRectangle(cornerRadius: 24, style: .continuous).fill(look.ink.opacity(hover.on ? 0.12 : 0.08)))
            .contentShape(RoundedRectangle(cornerRadius: 24, style: .continuous))
            .animation(.easeOut(duration: 0.15), value: name)
        }.buttonStyle(Press()).onHover { hover.on = $0 }
            .accessibilityLabel("Preset").accessibilityValue("\(name), \(foot)").accessibilityHint("Opens the list of presets")
    }
}

private struct PresetRow: View {
    static let height: CGFloat = 44
    let name: String, about: String, line: String, speed: Preset.Speed?, doubled: Bool, run: PresetStore.Run?, chosen: Bool
    var deleting = false
    var delete: (() -> Void)?
    let pick: () -> Void
    @Environment(\.look) private var look
    @StateObject private var hover = Flag()

    private var ink: Color { chosen ? look.paper : look.ink }
    private func number(_ v: Double?, _ below: String?) -> some View {
        VStack(alignment: .trailing, spacing: 1) {
            Text(v.map { String(Int($0.rounded())) } ?? "-").font(.system(size: 14, weight: .semibold, design: .monospaced)).foregroundStyle(ink.opacity(v == nil ? 0.35 : 1))
            if let below { Text(below).font(.system(size: 10, design: .monospaced)).foregroundStyle(ink.opacity(0.6)) }
        }.monospacedDigit().lineLimit(1).frame(width: PresetList.column, alignment: .trailing)
            .help(doubled ? "The upper figure is rendered FPS. The lower estimate assumes one generated image per rendered frame." : "Rendered frames per second")
    }
    private var spoken: String {
        let parts = [speed.map { "\(Int($0.sprinting.rounded())) frames per second sprinting, \(Int($0.standing.rounded())) standing" }, run.map { "\(Int($0.fps.rounded())) in your last run" }].compactMap { $0 }
        return parts.isEmpty ? "Not measured" : parts.joined(separator: ", ")
    }
    private func estimated(_ v: Double?) -> String? { doubled ? v.map { "\(Int(($0 * 2).rounded())) est." } : nil }

    var body: some View {
        HStack(spacing: 0) {
            Button(action: pick) {
                HStack(spacing: 0) {
                    Text(name).font(.system(size: 13, weight: .semibold, design: .monospaced)).kerning(0.8).foregroundStyle(ink).frame(width: 76, alignment: .leading)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(about).font(.system(size: 13)).foregroundStyle(ink)
                        Text(line).font(.system(size: 10, design: .monospaced)).foregroundStyle(ink.opacity(0.6)).minimumScaleFactor(0.8)  // people and cars apart make a long line
                    }.lineLimit(1)
                    Spacer(minLength: 8)
                    number(speed?.standing, estimated(speed?.standing))
                    number(speed?.sprinting, estimated(speed?.sprinting) ?? speed.map { "low \(Int($0.lowest.rounded()))" })
                    number(run?.fps, estimated(run?.fps) ?? run.map { "\($0.minutes) min" })
                }.padding(.leading, 12).contentShape(Rectangle())
            }.buttonStyle(Press())
                .accessibilityLabel("\(name). \(about). \(line)").accessibilityAddTraits(chosen ? .isSelected : [])
                .accessibilityValue(spoken).accessibilityActions { if let delete { Button(deleting ? "Really delete \(name)" : "Delete \(name)", action: delete) } }
            // Only the user's own presets can go, and only with a second click.
            ZStack {
                if let delete {
                    Button(action: delete) {
                        Image(systemName: deleting ? "trash.fill" : "xmark").font(.system(size: 11, weight: .bold)).foregroundStyle(ink.opacity(deleting ? 1 : 0.6)).frame(width: 32, height: Self.height).contentShape(Rectangle())
                    }.buttonStyle(Press()).help(deleting ? "Click again to delete \(name)" : "Delete \(name)").accessibilityHidden(true)
                        .opacity(hover.on || deleting ? 1 : 0.01)  // there for the Tab key
                }
            }.frame(width: 32, height: Self.height)
        }
        .frame(height: Self.height)
        .background(RoundedRectangle(cornerRadius: 12, style: .continuous).fill(look.ink.opacity(chosen ? 1 : hover.on ? 0.1 : 0)))
        .onHover { hover.on = $0 }
    }
}

/// The dropdown: every preset with what it sets and how fast it ran, and a way to keep the current picks as a new one.
struct PresetList: View {
    static let column: CGFloat = 80, width: CGFloat = 621, most = 9
    @ObservedObject var choices: Choices
    @ObservedObject var store: PresetStore
    @ObservedObject var panel: PresetPanel
    @Environment(\.look) private var look
    @FocusState private var writing: Bool

    private var now: Preset? { choices.preset }
    /// The cards' own picks, also while SAFE covers them.
    private var custom: Picks? { choices.own }
    /// The own picks from before, to go back to after trying a preset.
    private var earlier: Picks? { store.custom.flatMap { c in !c.known || c.tidy == custom || store.all.contains { !$0.isSafe && $0.picks.tidy == c.tidy } ? nil : c } }
    private var count: Int { store.all.count + (custom == nil ? 0 : 1) + (earlier == nil ? 0 : 1) }

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 0) {
                Caption(text: "FPS")
                Spacer()
                ForEach(["Standing", "Sprinting", "You"], id: \.self) { Caption(text: $0).frame(width: Self.column, alignment: .trailing) }
            }.padding(.leading, 12).padding(.trailing, 32).frame(height: 36)
                .help("Real frames per second. Standing and sprinting were measured on this Mac in the city (\(store.measured)). You is your own last run with these settings.")
            if count > Self.most {
                let height = (CGFloat(Self.most) - 0.5) * PresetRow.height  // half a row at the edge shows that there is more
                if store.live {
                    ScrollViewReader { s in
                        ScrollView { rows }.scrollIndicators(.never).frame(height: height)
                            .onAppear { DispatchQueue.main.async { s.scrollTo(now?.id ?? "custom") } }
                            .onChange(of: now?.id) { _, id in s.scrollTo(id ?? "custom") }
                    }
                } else { rows.frame(height: height, alignment: .top).clipped() }  // a ScrollView stays empty in pictures
            } else { rows }
            foot.frame(height: 44)
        }
        .padding(.horizontal, 8).padding(.vertical, 4).frame(width: Self.width)
        .background(RoundedRectangle(cornerRadius: 24, style: .continuous).fill(look.paper))
        .overlay(RoundedRectangle(cornerRadius: 24, style: .continuous).strokeBorder(look.ink.opacity(0.24), lineWidth: 1))
    }

    private var rows: some View {
        VStack(spacing: 0) {
            ForEach(store.all) { p in
                let own = store.mine.contains { $0.id == p.id }
                PresetRow(name: p.name, about: p.about ?? "Your own", line: p.isSafe ? "720P  FSR 67%  CROWD 100%" : p.picks.line, speed: p.speed, doubled: !p.isSafe && p.picks.frameGen,
                          run: store.run(p.isSafe ? Choices.safeKey : p.picks.key), chosen: now?.id == p.id, deleting: panel.deleting == p.id,
                          delete: own ? { if panel.deleting == p.id { store.delete(p); panel.deleting = nil } else { panel.deleting = p.id } } : nil) { choices.apply(p); panel.open = false }.id(p.id)
            }
            if let c = custom { row("CUSTOM", now == nil ? "What the cards say now" : "Your last own settings", c, chosen: now == nil).id("custom") }
            if let c = earlier { row(custom == nil ? "CUSTOM" : "EARLIER", custom == nil ? "Your last own settings" : "Your own settings before that", c, chosen: false) }
        }
    }

    private func row(_ name: String, _ about: String, _ c: Picks, chosen: Bool) -> PresetRow {
        PresetRow(name: name, about: about, line: c.line, speed: nil, doubled: c.frameGen, run: store.run(c.key), chosen: chosen) { choices.set(c); panel.open = false }
    }

    @ViewBuilder private var foot: some View {
        if let now {
            Caption(text: now.isSafe ? "Safe locks the other cards, pick another one first" : "Change size, upscaling, frames or crowd for your own").frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 12)
        } else if panel.typing {
            let n = panel.name.trimmingCharacters(in: .whitespaces), bad = store.taken(n), free = !n.isEmpty && !bad
            HStack(spacing: 12) {
                TextField("NAME", text: $panel.name).textFieldStyle(.plain).font(.system(size: 13, weight: .semibold, design: .monospaced)).foregroundStyle(look.ink)
                    .focused($writing).frame(width: 90).onSubmit(save)
                    .onChange(of: panel.name) { _, v in let c = Preset.clean(v); if c != v { panel.name = c } }
                    .onAppear { DispatchQueue.main.async { writing = true } }.accessibilityLabel("Name of the preset")
                Caption(text: bad ? "This name is taken" : store.has(n) ? "Changes your \(n)" : "Up to \(Preset.longest) letters", strength: 0.6)
                Spacer(minLength: 0)
                TextButton(title: "Cancel", help: "Don't save") { panel.typing = false }
                TextButton(title: "Save", help: "Keep the current settings under this name", action: save).opacity(free ? 1 : 0.35).allowsHitTesting(free)
            }.padding(.leading, 12)
        } else {
            HStack { TextButton(title: "Save these settings as a preset", help: "Keeps the current settings under a name of your own") { panel.typing = true }; Spacer() }.padding(.leading, 4)
        }
    }
    private func save() { if store.save(panel.name, choices.picks) { panel.typing = false } }
}
