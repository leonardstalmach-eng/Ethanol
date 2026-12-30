import SwiftUI

// Pictures of the app without a window or a screen recording: look at them after every change to the look.

/// Draws the app's icon, and pictures of every state for checking the look without a screen recording.
@MainActor enum Pictures {
    static func save(_ v: some View, _ path: String, scale: CGFloat) {
        let r = ImageRenderer(content: v)
        r.scale = scale
        guard let i = r.cgImage, let d = NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:]) else { print("no picture for \(path)"); return }
        try? d.write(to: URL(fileURLWithPath: path))
    }

    /// A drop in a field of dots.
    nonisolated static let drop = ["......#......", ".....###.....", ".....###.....", "....#####....", "...#######...", "...#######...",
                               "..#########..", "..#o#######..", "..#o#######..", "...#o#####...", "....#####...."]
    static func icon(_ path: String) {
        let n = 13, pitch: CGFloat = 54
        save(ZStack {
            RoundedRectangle(cornerRadius: 185, style: .continuous).fill(.black).frame(width: 824, height: 824)
            Canvas { g, size in
                for y in 0..<n { for x in 0..<n {
                    let row = drop.indices.contains(y - 1) ? Array(drop[y - 1]) : []
                    let lit = !row.isEmpty && row[x] == "#"
                    let r: CGFloat = lit ? 23 : 5
                    let c = CGPoint(x: size.width / 2 + CGFloat(x - 6) * pitch, y: size.height / 2 + CGFloat(y - 6) * pitch)
                    g.fill(Path(ellipseIn: CGRect(x: c.x - r, y: c.y - r, width: 2 * r, height: 2 * r)), with: .color(.white.opacity(lit ? 1 : 0.3)))
                } }
            }.frame(width: 824, height: 824)
        }.frame(width: 1024, height: 1024), path, scale: 1)
    }

    static func all(_ dir: String) {
        DragArea.drawn = false
        Choices.remembers = false  // nothing here may change what the user picked or the game's settings
        save(FPSBadge(value: 28), "\(dir)/fps.png", scale: 4)
        let stamp = Date(timeIntervalSince1970: 0)
        for white in [false, true] {
            for count: Int? in [nil, 2428] {
                let name = (count == nil ? "cache" : "shaders") + (white ? "-white" : "")
                let progress = ShaderStartup.Status(phase: count == nil ? .checking : .compiling,
                                                    pending: count, start: stamp, updated: stamp)
                save(ShaderBanner(status: progress, now: stamp.addingTimeInterval(count == nil ? 3 : 42), white: white),
                     "\(dir)/\(name).png", scale: 2)
            }
        }
        let speeds: [Double] = [31, 28, 30, 29, 28, 26, 27, 28, 29, 25, 27, 28, 28, 29, 30, 29, 31, 30, 31, 28, 28, 33, 31, 29, 27, 26, 27, 28, 28, 28]
        let readings = (0..<150).map { Reading(time: Date(timeIntervalSince1970: Double($0) * 5), fps: 27.9, draws: 6000) }
        let states: [(String, Bool, Game.Phase, [Double])] = [("ready", false, .ready, []), ("starting", false, .starting, []), ("running", false, .running, speeds),
            ("stopped", false, .failed("The graphics stopped responding, so the game was closed."), []), ("ready-white", true, .ready, []), ("running-white", true, .running, Array(speeds.prefix(12))), ("safe", false, .ready, []),
            ("sprint", false, .ready, []), ("boost", false, .ready, []),
            ("presets", false, .ready, []), ("presets-white", true, .ready, []), ("presets-custom", false, .ready, []), ("presets-many", false, .ready, []), ("presets-safe", false, .ready, [])]
        for (name, white, phase, h) in states {
            let g = Game(live: false), s = PresetStore(live: false), c = Choices(store: s), m = Matrix(), panel = PresetPanel()
            c.white = white; c.safe = false
            let profile = ["sprint", "boost"].contains(name) ? name : "normal"
            c.set(s.builtIn.first { $0.id == profile }?.picks ?? c.picks)
            if name == "safe" { c.safe = true }
            if name.hasPrefix("presets") {
                var mine = c.picks; mine.size = "1920x1080"; mine.frameGen = true
                let own = (1...(name == "presets-many" ? 5 : 1)).map { i in Preset(id: "own-\(i)", name: i == 1 ? "CITY" : "MINE \(i)", picks: Picks(size: mine.size, upscaler: "fsr", scale: "0.50", frameGen: i % 2 == 0, people: "\(i == 1 ? 10 : 40)%", traffic: "25%")) }
                s.pretend(own: own, runs: [c.key: .init(fps: 28.9, minutes: 12), own[0].picks.key: .init(fps: 27.4, minutes: 31), mine.key: .init(fps: 21.2, minutes: 8)], custom: mine)
                if name == "presets-custom" { c.set(mine); panel.typing = true; panel.name = "NIGHT" }
                if name == "presets-safe" { c.set(mine); c.safe = true }
                panel.open = true
            }
            g.pretend(phase, history: h, last: readings, minutes: 12)
            let v = Main(game: g, choices: c, matrix: m, panel: panel)
            v.show(true); m.settle(4)
            save(v, "\(dir)/\(name).png", scale: 2)
        }
        let state = "state god=1 stamina=1 enter=1 power=5 traffic=0.5 people=1 clock=17:42 wanted=2 ready=1 dcrowd=24 dbackup=2 dcam=1 look=8 tornado=1 gun=16 build=1 mysize=2.5 sticky=1 teama=8 teamb=1 teamsize=10 chaosmode=30 guards=4"
        let down = { (n: Int) in Array(repeating: "key down", count: n) }
        let sandbox = ["open"] + down(7) + ["key pick"]
        let menus: [(String, Bool, [String])] = [("menu-main", false, ["open", "key down"]), ("menu-player", false, ["open", "key down", "key pick"] + down(3)),
            ("menu-cars", false, ["open"] + down(4) + ["key pick"] + down(4) + ["key pick"] + down(12)), ("menu-search", false, ["open", "key search"] + "ban".map { "char \($0)" }),
            ("menu-white", true, ["open"] + down(3) + ["key pick"] + down(8)), ("menu-dance", false, ["open"] + down(5) + ["key pick"] + down(7)), ("menu-emotes", false, ["open"] + down(5) + ["key pick", "key pick"] + down(2)),
            ("menu-fun", false, ["open"] + down(6) + ["key pick"] + down(5)), ("menu-chaos", false, ["open"] + down(6) + ["key pick"] + down(4) + ["key pick"] + down(2)),
            ("menu-empty", false, ["open", "key pick"]), ("menu-note", false, ["note Here is Banshee"]),
            ("menu-sandbox", false, sandbox + down(5)), ("menu-toygun", false, sandbox + ["key pick"] + down(4)), ("menu-toybox", false, sandbox + down(1) + ["key pick"]),
            ("menu-toys", false, sandbox + down(1) + ["key pick"] + down(2) + ["key pick"] + down(9)), ("menu-toys-white", true, sandbox + down(1) + ["key pick"] + down(5) + ["key pick"] + down(3)),
            ("menu-sets", false, sandbox + down(2) + ["key pick"] + down(2)), ("menu-tricks", false, sandbox + down(3) + ["key pick"] + down(2)), ("menu-games", false, sandbox + down(4) + ["key pick"] + down(5)),
            ("menu-fight", false, sandbox + down(4) + ["key pick", "key down", "key pick"] + down(3)), ("menu-sandbox-search", false, ["open", "key search"] + "gi".map { "char \($0)" }),
            ("menu-hud", false, ["hud 72 km/h   41 s"]), ("menu-hud-note", true, ["hud Wave 3, 12 left", "note They are coming"]), ("menu-hud-long", false, ["hud Something new in 12 s: everybody nearby piles onto your car"]),
            ("menu-hud-open", false, sandbox + down(4) + ["key pick", "hud Wave 3, 12 left"])]
        for (name, white, lines) in menus {
            let c = Choices(store: PresetStore(live: false)), m = MenuModel(store: nil)
            c.white = white
            m.pretend([state] + lines)
            save(MenuView(menu: m, choices: c).frame(width: MenuView.width, height: 476).padding(24).background(Color(white: 0.45)), "\(dir)/\(name).png", scale: 2)
        }
    }
}
