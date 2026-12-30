import SwiftUI

// The look made of dots: DotFont (5x7 letters; a character that is missing there is not drawn at all), DotText (still
// text), and Matrix/MatrixView (the big field at the top: a word, or the frame rate over time). Nothing is redrawn
// between two readings while the game runs, because the game needs every core.

/// A 5x7 dot font, drawn for this app. Letters keep their own width, so I and 1 sit close.
enum DotFont {
    static let rows = 7
    private static let art: [Character: [String]] = [
        "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
        "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
        "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
        "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
        "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
        "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
        "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."],
        "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
        "I": ["###", ".#.", ".#.", ".#.", ".#.", ".#.", "###"],
        "J": ["..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.."],
        "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
        "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
        "M": ["#...#", "##.##", "#.#.#", "#...#", "#...#", "#...#", "#...#"],
        "N": ["#...#", "#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#"],
        "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
        "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
        "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
        "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
        "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
        "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
        "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
        "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
        "W": ["#...#", "#...#", "#...#", "#...#", "#.#.#", "##.##", "#...#"],
        "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
        "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
        "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
        "0": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
        "1": [".#.", "##.", ".#.", ".#.", ".#.", ".#.", "###"],
        "2": [".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"],
        "3": [".###.", "#...#", "....#", "..##.", "....#", "#...#", ".###."],
        "4": ["...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."],
        "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
        "6": [".###.", "#....", "#....", "####.", "#...#", "#...#", ".###."],
        "7": ["#####", "....#", "...#.", "..#..", "..#..", "..#..", "..#.."],
        "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
        "9": [".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."],
        "%": ["##..#", "##..#", "...#.", "..#..", ".#...", "#..##", "#..##"],
        "-": ["...", "...", "...", "###", "...", "...", "..."],
        " ": ["...", "...", "...", "...", "...", "...", "..."],
    ]

    static func has(_ c: Character) -> Bool { art[c] != nil }

    struct Point: Hashable { let x: Int, y: Int }

    static func layout(_ text: String) -> (cols: Int, on: [Point]) {
        var x = 0, on: [Point] = []
        for ch in text.uppercased() {
            guard let glyph = art[ch] else { continue }
            for (y, row) in glyph.enumerated() {
                for (dx, c) in row.enumerated() where c == "#" { on.append(Point(x: x + dx, y: y)) }
            }
            x += glyph[0].count + 1
        }
        return (max(0, x - 1), on)
    }
}

/// Still text made of dots.
struct DotText: View {
    let text: String
    var pitch: CGFloat = 4
    var body: some View {
        let l = DotFont.layout(text)
        Canvas { g, _ in
            let d = pitch * 0.82
            var p = Path()
            for q in l.on {
                p.addEllipse(in: CGRect(x: CGFloat(q.x) * pitch + (pitch - d) / 2, y: CGFloat(q.y) * pitch + (pitch - d) / 2, width: d, height: d))
            }
            g.fill(p, with: .foreground)
        }
        .frame(width: CGFloat(l.cols) * pitch, height: CGFloat(DotFont.rows) * pitch)
        .accessibilityElement()
        .accessibilityLabel(text)
    }
}

/// What the big matrix shows.
enum Scene: Equatable {
    case word(String, energy: Double)
    case speed(Int, [Double])
}

/// The big matrix. Every dot eases to its target, a column later the further right it is. While the game runs
/// nothing is redrawn between two readings: the game needs every core.
final class Matrix: ObservableObject {
    static let cols = 55, rows = 13, fpsPerRow = 3.0, historyCols = 30
    @Published private(set) var frame = 0
    private(set) var now = [Double](repeating: 0, count: cols * rows)
    private var goal = [Double](repeating: 0, count: cols * rows)
    private var changed = 0.0
    private var clock = 0.0
    private var level = 0.0, energy = 0.4
    private var last = CACurrentMediaTime()
    private var timer: Timer?
    private(set) var scene = Scene.word("ETHANOL", energy: 0.4)
    var visible = true {
        didSet {
            guard visible != oldValue else { return }
            if !visible { snap() }
            else if isWord { wake() }
        }
    }
    private let still = NSWorkspace.shared.accessibilityDisplayShouldReduceMotion

    init() { set(scene, animated: false) }

    func set(_ s: Scene, animated: Bool = true) {
        if animated && s == scene { return }
        scene = s
        for i in goal.indices { goal[i] = 0 }
        func put(_ x: Int, _ y: Int, _ v: Double) {
            if x >= 0, x < Self.cols, y >= 0, y < Self.rows { goal[y * Self.cols + x] = v }
        }
        switch s {
        case .word(let w, let e):
            energy = e
            let l = DotFont.layout(w), x0 = (Self.cols - l.cols) / 2
            for p in l.on { put(x0 + p.x, 3 + p.y, 1) }
        case .speed(let fps, let history):
            let l = DotFont.layout(String(min(fps, 999)))
            for p in l.on { put(2 + p.x, 3 + p.y, 1) }
            let x0 = Self.cols - 2 - Self.historyCols, base = Self.rows - 2
            let target = base + 1 - Int((30 / Self.fpsPerRow).rounded())
            for x in 0..<Self.historyCols { put(x0 + x, target, 0.16) }
            let h = history.suffix(Self.historyCols)
            for (i, v) in h.enumerated() {
                let x = x0 + Self.historyCols - h.count + i
                let top = min(Self.rows - 2, max(1, Int((v / Self.fpsPerRow).rounded())))
                for k in 0..<top { put(x, base - k, k == top - 1 ? 1 : 0.34) }
            }
        }
        changed = clock
        if !animated || !visible || still { snap() }
        if animated || isWord { wake() }
    }

    private func snap() {
        sleep()
        level = isWord ? 1 : 0
        now = goal
        if isWord { addLiquid() }
        frame += 1
    }

    private var isWord: Bool { if case .word = scene { return true } else { return false } }

    private func wake() {
        guard visible, !still, timer == nil else { return }
        last = CACurrentMediaTime()
        let t = Timer(timeInterval: 1 / 30, repeats: true) { [weak self] _ in self?.tick() }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }
    private func sleep() { timer?.invalidate(); timer = nil }

    private func liquid(_ x: Int, _ y: Int) -> Double {
        let fx = Double(x), a = 0.7 + energy * 1.6
        let surface = 8.2 - energy * 1.4 + sin(fx * 0.23 + clock * (0.7 + energy * 1.8)) * a + sin(fx * 0.11 - clock * (0.5 + energy)) * a * 0.7
        let depth = Double(y) - surface
        if depth < -0.5 { return 0 }
        return (depth < 0.5 ? 0.38 : max(0.12, 0.28 - depth * 0.03)) * level
    }
    private func addLiquid() {
        for y in 0..<Self.rows { for x in 0..<Self.cols { let i = y * Self.cols + x; now[i] = max(goal[i], liquid(x, y)) } }
    }

    private func tick() {
        guard visible else { sleep(); return }
        let t = CACurrentMediaTime(), dt = min(0.1, t - last)
        last = t
        clock += dt
        let wantLevel = isWord ? 1.0 : 0.0
        level += (wantLevel - level) * min(1, dt * 3)
        if abs(level - wantLevel) < 0.01 { level = wantLevel }
        var moving = 0.0
        for y in 0..<Self.rows {
            for x in 0..<Self.cols {
                let i = y * Self.cols + x
                if clock - changed < Double(x) * 0.007 { moving = 1; continue }
                let g = max(goal[i], level > 0 ? liquid(x, y) : 0), d = g - now[i]
                now[i] = abs(d) < 0.004 ? g : now[i] + d * min(1, dt * 11)
                moving = max(moving, abs(d))
            }
        }
        frame += 1
        // The liquid moves while this app is in front, or while the game starts.
        let ambient = isWord && !still && (NSApp?.isActive ?? false || energy == 1)
        if !ambient && moving < 0.004 && level == wantLevel { sleep() }
    }

    /// For pictures of the app: lets the animation run to its end at once.
    func settle(_ seconds: Double) {
        sleep()
        var left = seconds
        while left > 0 { last = CACurrentMediaTime() - 0.033; tick(); left -= 0.033 }
        sleep()
    }
}

struct MatrixView: View {
    @ObservedObject var matrix: Matrix
    let ink: Color
    static let pitch: CGFloat = 16
    var body: some View {
        Canvas { g, _ in
            _ = matrix.frame
            let p = Self.pitch
            for y in 0..<Matrix.rows {
                for x in 0..<Matrix.cols {
                    let v = matrix.now[y * Matrix.cols + x], r = 1.3 + 5.0 * v
                    let c = CGPoint(x: (CGFloat(x) + 0.5) * p, y: (CGFloat(y) + 0.5) * p)
                    g.fill(Path(ellipseIn: CGRect(x: c.x - r, y: c.y - r, width: r * 2, height: r * 2)), with: .color(ink.opacity(0.2 + 0.8 * v)))
                }
            }
        }
        .frame(width: CGFloat(Matrix.cols) * Self.pitch, height: CGFloat(Matrix.rows) * Self.pitch)
    }
}
