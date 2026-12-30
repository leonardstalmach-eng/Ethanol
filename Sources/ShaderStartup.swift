import SwiftUI

/// The renderer can drain one batch and then discover thousands more. Keep
/// tracking until the render-phase release, without guessing a total or ETA.
struct ShaderStartup {
    struct Status: Equatable {
        enum Phase { case checking, preparing, compiling, stalled }
        let phase: Phase
        let pending: Int?
        let start: Date
        let updated: Date

        var heading: String {
            switch phase {
            case .checking: return "Checking shader cache"
            case .preparing: return "Preparing shaders"
            case .compiling: return "Compiling shaders"
            case .stalled: return "Waiting for graphics"
            }
        }
        var count: String? { pending.map { $0.formatted(.number.locale(Locale(identifier: "en_US"))) } }
        func time(_ now: Date) -> String {
            let sec = max(0, Int(now.timeIntervalSince(start)))
            return String(format: "%02d:%02d", sec/60, sec%60)
        }
    }

    private var start: Date?
    private var shown: Status?
    private(set) var finished = false
    private mutating func finish() { finished = true; shown = nil }
    func current(at now: Date) -> Status? {
        guard let shown, (-1...20).contains(now.timeIntervalSince(shown.updated)) else { return nil }
        return shown
    }
    private mutating func show(_ phase: Status.Phase, at time: Date, count: Int? = nil) {
        if start == nil { start = time }
        shown = Status(phase: phase, pending: count, start: start ?? time, updated: time)
    }
    mutating func event(_ line: Substring, at time: Date) {
        guard !finished else { return }
        if line.contains("the title's render phases are built") ||
           line.contains("no thread for their progress") || line.contains("DLSS: first frame evaluated") {
            finish()
        } else if line.contains("performance advisor: alert shown") {
            // Yield the spot to memory warnings immediately. Never mask them.
            guard line.contains("kind=Shaders") else { finish(); return }
            if let r = line.range(of: "Preparing shaders, "),
               let n = Int(line[r.upperBound...].prefix { $0.isNumber || $0 == "," }.filter(\.isNumber)), n > 0 {
                show(.compiling, at: time, count: n)
            }
        } else if line.contains("pipelines: no progress for 30 seconds") {
            show(.stalled, at: time)
        } else if line.contains("startup queue drained") {
            // A second batch often starts immediately after this one.
            shown = nil
        } else if line.contains("creations in earlier runs are queued") {
            show(.preparing, at: time)
        } else if line.contains("host pipeline workers: started") || line.contains("selective startup for lazy compilation") {
            show(.checking, at: time)
        }
    }
    mutating func frame(_ line: Substring, draws: Int, at time: Date) {
        guard !finished else { return }
        guard draws < 250 else { finish(); return }
        guard let end = line.range(of: " being made)")?.lowerBound,
              let open = line[..<end].lastIndex(of: "("),
              let count = Int(line[line.index(after: open)..<end]), count >= 0 else { return }
        // A zero in the account picker is genuine idle time. It is not a
        // signal to stop watching for the next queue after the player selects A.
        if count == 0 { shown = nil; return }
        show(.compiling, at: time, count: count)
    }
}

/// A small in-game companion to the launcher's dot matrix. Only the time,
/// sample and highlight change, once a second at most while the card is visible.
struct ShaderBanner: View {
    let status: ShaderStartup.Status
    let now: Date
    let white: Bool
    var look: Look { Look(white: white) }
    static let size = CGSize(width: 698, height: 94)
    static func frame(in game: CGRect, on screen: CGRect, safeTop: CGFloat) -> CGRect? {
        let area = game.intersection(screen)
        guard area.width >= 460, area.height >= 256 else { return nil }
        let unit = min(game.height / 720, game.width / 1280)
        let scale = min(max(0.65, unit), (area.width - 24) / size.width)
        let top = min(area.maxY, screen.maxY - safeTop)
        let width = floor(size.width * scale), height = floor(size.height * scale)
        return CGRect(x: floor(area.midX - width/2), y: floor(top - 5 * scale - height), width: width, height: height)
    }
    private var drop: some View {
        Canvas { context, size in
            let pitch: CGFloat = 4
            let wave = Int(now.timeIntervalSince(status.start)) % 11
            for y in 0..<13 {
                let row = Pictures.drop.indices.contains(y-1) ? Array(Pictures.drop[y-1]) : []
                for x in 0..<13 {
                    let bright = !row.isEmpty && row[x] == "#"
                    let radius: CGFloat = bright ? 1.65 : 0.75
                    let alpha: Double = bright ? (y == 11 - wave ? 0.48 : 1) : 0.20
                    let rect = CGRect(x: (CGFloat(x)+0.5)*pitch-radius, y: (CGFloat(y)+0.5)*pitch-radius,
                                      width: 2*radius, height: 2*radius)
                    context.fill(Path(ellipseIn: rect), with: .color(look.ink.opacity(alpha)))
                }
            }
        }.frame(width: 52, height: 52).accessibilityHidden(true)
    }
    private func small(_ title: String) -> some View {
        Text(title).font(.system(size: 10, weight: .medium, design: .monospaced))
            .kerning(1).foregroundStyle(look.ink.opacity(0.66))
    }
    var body: some View {
        HStack(spacing: 18) {
            drop
            VStack(alignment: .leading, spacing: 9) {
                DotText(text: "ETHANOL", pitch: 2)
                Text(status.heading).font(.system(size: 20, weight: .medium)).tracking(-0.4)
            }
            Spacer(minLength: 4)
            if let count = status.count {
                VStack(alignment: .trailing, spacing: 6) {
                    small("IN QUEUE")
                    Text(count).font(.system(size: 23, weight: .medium, design: .rounded)).monospacedDigit()
                }
                Rectangle().fill(look.ink.opacity(0.15)).frame(width: 1, height: 34)
            }
            VStack(alignment: .trailing, spacing: 6) {
                small("ELAPSED")
                Text(status.time(now)).font(.system(size: 23, weight: .medium, design: .rounded)).monospacedDigit()
            }
        }
        .lineLimit(1).foregroundStyle(look.ink).padding(.leading, 22).padding(.trailing, 28)
        .frame(width: Self.size.width, height: Self.size.height)
        .background(look.paper, in: RoundedRectangle(cornerRadius: 22, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 22, style: .continuous).strokeBorder(look.ink.opacity(0.2), lineWidth: 1))
        .accessibilityElement(children: .combine)
    }
}
