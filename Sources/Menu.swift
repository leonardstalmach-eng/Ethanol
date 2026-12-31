import AppKit
import Network
import SwiftUI

// The in-game menu: MenuLink (the socket to EthanolMenu.asi inside the game, 127.0.0.1 only), MenuModel (pages, search,
// favourites, what each entry sends), MenuView, and MenuPanel, which lays it over the game without taking the keyboard.
// The other half is ethanol/menu/source/EthanolMenu.cpp. Both sides send one line of text per message.

/// The line to EthanolMenu.asi inside the game: one line of text per message, on this Mac only.
final class MenuLink {
    var heard: ((String) -> Void)?
    var changed: ((Bool) -> Void)?
    private(set) var up = false
    private var connection: NWConnection?
    private var rest = Data()

    func tryConnect() {
        guard connection == nil, let s = try? String(contentsOf: Places.menuLink, encoding: .utf8) else { return }
        let w = s.split(whereSeparator: \.isWhitespace)
        guard w.count == 2, let n = UInt16(w[0]), let port = NWEndpoint.Port(rawValue: n) else { return }
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        tcp.connectionTimeout = 2
        let c = NWConnection(host: "127.0.0.1", port: port, using: NWParameters(tls: nil, tcp: tcp))
        connection = c
        c.stateUpdateHandler = { [weak self, weak c] st in
            guard let self, let c, c === self.connection else { return }
            switch st {
            case .ready:
                self.up = true
                self.send(String(w[1]))
                self.read(c)
                self.changed?(true)
            case .waiting, .failed, .cancelled: self.drop()
            default: break
            }
        }
        c.start(queue: .main)
    }
    func drop() {
        guard let c = connection else { return }
        connection = nil
        rest = Data()
        c.stateUpdateHandler = nil
        c.cancel()
        if up { up = false; changed?(false) }
    }
    func send(_ line: String) {
        guard up else { return }
        connection?.send(content: Data((line + "\n").utf8), completion: .contentProcessed { _ in })
    }
    private func read(_ c: NWConnection) {
        c.receive(minimumIncompleteLength: 1, maximumLength: 16384) { [weak self, weak c] d, _, end, e in
            guard let self, let c, c === self.connection else { return }
            if let d { self.rest.append(d) }
            while let i = self.rest.firstIndex(of: 10) {
                let l = String(decoding: self.rest[self.rest.startIndex..<i], as: UTF8.self)
                self.rest = Data(self.rest[(i + 1)...])
                self.heard?(l)
            }
            if end || e != nil { self.drop() } else { self.read(c) }
        }
    }
}

struct Entry: Identifiable {
    enum Kind {
        case page(String)            // opens that page
        case act(String)             // sends that line to the game
        case toggle(String)          // a switch the game keeps
        case choice(String, String)  // looks like a switch: on while the game's value is this one, 0 is none of them
        case step(String, [Double], [String])  // a value the game keeps, picked from a few
        case save                    // remembers where the player stands
    }
    let id: String, title: String, kind: Kind
    var about = ""  // how it works, for the foot of the menu; for what comes from a long list, which list that is
    var listed: Bool { if case .act(let line) = kind { return !line.hasPrefix("do ") } else { return false } }
}

/// Everything the menu can do, and where the player is in it.
final class MenuModel: ObservableObject {
    struct Page { let title: String; var rows: [Entry] }
    struct Lists: Decodable {
        struct Thing: Decodable { let name, key: String; init(from d: Decoder) throws { var c = try d.unkeyedContainer(); name = try c.decode(String.self); key = try c.decode(String.self) } }
        struct Spot: Decodable { let name: String, x, y, z: Double
            init(from d: Decoder) throws { var c = try d.unkeyedContainer(); name = try c.decode(String.self); x = try c.decode(Double.self); y = try c.decode(Double.self); z = try c.decode(Double.self) } }
        struct Group: Decodable { let name: String, things: [Thing], every: Bool
            init(from d: Decoder) throws { var c = try d.unkeyedContainer(); name = try c.decode(String.self); things = try c.decode([Thing].self); every = c.isAtEnd ? true : try c.decode(Bool.self) } }
        struct Area: Decodable { let name: String, spots: [Spot]
            init(from d: Decoder) throws { var c = try d.unkeyedContainer(); name = try c.decode(String.self); spots = try c.decode([Spot].self) } }
        let vehicles, people, weapons: [Group], places: [Area], weather: [Thing]
        let toys: [Group]?  // put in by a script of its own, toys.py
    }

    @Published private(set) var open = false
    @Published private(set) var typing = false
    @Published private(set) var query = ""
    @Published private(set) var trail = ["main"]
    @Published private(set) var cursor = 0
    @Published private(set) var top = 0
    @Published private(set) var state: [String: String] = [:]
    @Published private(set) var note = ""
    @Published private(set) var hud = ""  // a game's score: stays until the game takes it away
    @Published private(set) var rows: [Entry] = []
    @Published private(set) var favourites: [String]
    var visible = 10 { didSet { settle() } }
    var send: (String) -> Void = { _ in }
    var opened: (Bool) -> Void = { _ in }
    var music: (String) -> Void = { _ in }

    private(set) var pages: [String: Page] = [:]
    private var all: [Entry] = []                 // what search looks through
    private var words: [(String, [Substring])] = []
    private var byId: [String: Entry] = [:]
    private var at: [String: Int] = [:]           // the row each page was left on
    private var spots: [Lists.Spot] = []
    private(set) var cast: [String] = []          // whom and what the game may make up on the spot: backup dancers, falling cars and animals
    private var saved: [String]
    private var noteOff: DispatchWorkItem?
    private let store: UserDefaults?

    init(store: UserDefaults? = .standard) {
        self.store = store
        favourites = store?.stringArray(forKey: "favourites") ?? []
        saved = store?.stringArray(forKey: "places") ?? []
        build()
        show()
    }

    // MARK: what is in it

    private func build() {
        func act(_ id: String, _ t: String, _ line: String? = nil, _ about: String = "") -> Entry { Entry(id: id, title: t, kind: .act(line ?? "do \(id)"), about: about) }
        func on(_ id: String, _ t: String, _ about: String = "") -> Entry { Entry(id: id, title: t, kind: .toggle(id), about: about) }
        func page(_ id: String, _ t: String) -> Entry { Entry(id: "page:" + id, title: t, kind: .page(id)) }
        func step(_ id: String, _ t: String, _ v: [Double], _ n: [String], _ about: String = "") -> Entry { Entry(id: id, title: t, kind: .step(id, v, n), about: about) }
        func choice(_ key: String, _ n: Int, _ t: String, _ about: String) -> Entry { Entry(id: "\(key):\(n)", title: t, kind: .choice(key, "\(n)"), about: about) }
        func add(_ id: String, _ t: String, _ r: [Entry]) { pages[id] = Page(title: t, rows: r) }
        let l = Bundle.main.url(forResource: "lists", withExtension: "json").flatMap { try? Data(contentsOf: $0) }.flatMap { try? JSONDecoder().decode(Lists.self, from: $0) }

        add("main", "Ethanol", [page("favourites", "Favourites"), page("player", "Player"), page("weapons", "Weapons"), page("vehicle", "Vehicle"), page("spawn", "Get a vehicle"),
                                page("dance", "Dance"), page("fun", "Fun"), page("sandbox", "Sandbox"), page("places", "Places"), page("world", "Time and weather"), page("street", "Streets"), page("people", "People and animals")])
        add("favourites", "Favourites", [])
        add("player", "Player", [act("heal", "Heal"), on("god", "Can't be hurt"), on("nopolice", "No police"),
            step("wanted", "Wanted level", [0, 1, 2, 3, 4, 5], ["0", "1", "2", "3", "4", "5"]), act("clearwanted", "Lose the police"),
            on("ignored", "Nobody notices you"), on("stamina", "Endless stamina"), on("fastrun", "Run faster"), on("superjump", "Super jump"),
            on("noragdoll", "Never fall over"), on("invisible", "Invisible"), on("noclip", "Fly through walls", "WASD, space up, control down, shift faster"),
            act("launch", "Jump into the sky"), act("cash", "Add $250,000")])
        var guns = [act("allweapons", "Get every weapon", "weapons all " + (l?.weapons.filter(\.every).flatMap(\.things).map(\.key).joined(separator: " ") ?? "")),
                    on("ammo", "Endless ammo"), on("oneshot", "One-shot kills"), on("explosive", "Exploding bullets")]
        for g in l?.weapons ?? [] {
            add("w:" + g.name, g.name, g.things.map { Entry(id: "weapon:" + $0.key, title: $0.name, kind: .act("weapon \($0.key) \($0.name)"), about: g.name) })
            guns.append(page("w:" + g.name, g.name))
        }
        add("weapons", "Weapons", guns)
        add("vehicle", "Vehicle", [page("spawn", "Get a vehicle"), act("repair", "Repair"), act("flip", "Put it on its wheels"), act("boost", "Boost"), act("hop", "Hop"),
            on("cargod", "Can't be damaged"), on("autorepair", "Repairs itself"), on("seatbelt", "Stay in the seat"),
            step("power", "Engine power", [1, 2, 5, 10, 25], ["1x", "2x", "5x", "10x", "25x"]), on("fly", "Flying car", "W and S, steer with the camera"),
            on("autodrive", "Drives by itself"), act("drivewaypoint", "Drive to the waypoint"), act("nearcar", "Take the nearest one")])
        var cars = [on("enter", "Sit in it right away")]
        for g in l?.vehicles ?? [] {
            add("v:" + g.name, g.name, g.things.map { Entry(id: "vehicle:" + $0.key, title: $0.name, kind: .act("vehicle \($0.key) \($0.name)"), about: g.name) })
            cars.append(page("v:" + g.name, g.name))
        }
        add("spawn", "Get a vehicle", cars)
        var where_ = [act("waypoint", "Go to the waypoint"), act("back", "Back to where I was"), Entry(id: "save", title: "Save this place", kind: .save), page("saved", "Saved places")]
        for a in l?.places ?? [] {
            add("p:" + a.name, a.name, a.spots.map { Entry(id: "place:\(a.name):\($0.name)", title: $0.name, kind: .act("go \($0.x) \($0.y) \($0.z) \($0.name)"), about: a.name) })
            where_.append(page("p:" + a.name, a.name))
        }
        spots = l?.places.flatMap(\.spots) ?? []
        add("places", "Places", where_)
        add("saved", "Saved places", [])
        add("world", "Time and weather", [step("time", "Hour", (0..<24).map(Double.init), (0..<24).map { String(format: "%02d:00", $0) }), on("freezetime", "Stop the clock"),
            on("holdweather", "Keep the weather"), act("normalweather", "Let the weather change")]
            + (l?.weather ?? []).map { Entry(id: "weather:" + $0.key, title: $0.name, kind: .act("weather \($0.key) \($0.name)"), about: "Weather") } + [act("lightning", "Lightning")])
        let amount = [0, 0.25, 0.5, 0.75, 1, 1.5, 2], names = ["none", "25%", "50%", "75%", "100%", "150%", "200%"]
        add("street", "Streets", [step("traffic", "Traffic", amount, names, "On top of the setting in Ethanol"), step("people", "People", amount, names, "On top of the setting in Ethanol"),
            on("nocops", "No police patrols"), act("cleararea", "Clear 50 m around me")])
        var folk: [Entry] = []
        for g in l?.people ?? [] {
            add("n:" + g.name, g.name, g.things.map { Entry(id: "ped:" + $0.key, title: $0.name, kind: .act("ped \($0.key) \($0.name)"), about: g.name) })
            folk.append(page("n:" + g.name, g.name))
        }
        add("people", "People and animals", folk)

        // The numbers are the plugin's own: see Dance.h.
        func many(_ kind: String, _ about: String, _ names: [String], _ line: String, from: Int = 0) -> [Entry] {
            var r: [Entry] = []
            for (i, n) in names.enumerated() { r.append(Entry(id: kind + ":" + n, title: n, kind: .act("dance \(line) \(from + i)"), about: about)) }
            return r
        }
        let stop = Entry(id: "dancestop", title: "Stop dancing", kind: .act("dance stop"))
        var emotes = many("emote", "Emotes", ["Flamingo", "Palm Tree", "Gator Snap", "Low Rider", "Coin-Op", "Jet Ski", "Crab Walk", "Hurricane"], "emote")
        emotes.append(stop)
        add("emotes", "Emotes", emotes)
        let sets: [(String, String, [String])] = [("d:beach", "Beach", ["Vice Step", "Floor Drop", "Hands Up", "Headliner", "Spin Cycle", "Tap Out", "Full Tilt", "Two Step"]),
            ("d:club", "Club", ["Night Swim", "Sky High", "Slow Burn", "Peak Hour", "Loose Ends", "Mirrorball", "Main Stage", "Touchdown"]),
            ("d:afterparty", "Afterparty", ["Cafe Disco", "First Light", "Sway", "The Stretch", "Plus One", "Island Time", "Last Call", "Encore"])]
        for (i, d) in sets.enumerated() {
            var r = many("dance", d.1, d.2, "move", from: i * 8)
            r.append(stop)
            add(d.0, d.1, r)
        }
        var songs = [step("dvolume", "Volume", [0, 0.2, 0.4, 0.55, 0.7, 0.85, 1], ["off", "20%", "40%", "55%", "70%", "85%", "100%"])]
        songs.append(on("dtapes", "Old tapes", "The Funny Menu recordings where a dance has one"))
        songs.append(on("dbeat", "Dance to the beat", "The dance keeps time with the song"))
        songs += many("song", "Music", ["Sunvisor", "Wolf Moon", "Space Pier", "Sugar Rush", "High Tide", "Side Street", "Jet Fuel", "Sundown", "Check-In", "Balcony", "Neon Shells", "Coastline", "Tape 1", "Tape 2", "Tape 3", "Tape 4", "Tape 5"], "song")
        add("songs", "Music", songs)
        add("dance", "Dance", [page("emotes", "Emotes"), page("d:beach", "Beach"), page("d:club", "Club"), page("d:afterparty", "Afterparty"), act("danceset", "Play the beach set", "dance set"), stop, page("songs", "Music"),
            step("dcrowd", "Crowd", [0, 8, 24, 48], ["none", "8", "24", "48"], "People nearby join in"), step("dbackup", "Backup dancers", [0, 1, 2, 3, 4], ["0", "1", "2", "3", "4"], "Brought along just for the dance"),
            step("dlead", "Who dances", [0, 1, 2], ["me", "crowd", "both"], "Both: Jason and Lucia, when they are together"), on("dface", "Everybody faces me"), on("dcam", "Dance camera", "Circles around you"),
            step("dplay", "After a dance", [0, 1, 2], ["again", "stop", "mix"], "Mix: a new one every so often"), step("dlength", "Stop after", [0, 30, 60, 120, 300], ["never", "30 s", "1 min", "2 min", "5 min"])])

        add("powers", "Powers", [on("bullettime", "Bullet time", "Aim, and everything slows down"), step("slowmo", "Speed of time", [0.1, 0.25, 0.5, 0.75, 1], ["10%", "25%", "50%", "75%", "100%"]),
            on("gravgun", "Gravity gun", "Aim to lift people and cars, shoot to throw"), on("onepunch", "One punch", "Whoever you hit flies off"), act("push", "Force push"), act("blink", "Blink", nil, "Jumps 14 m to where you look"), act("hero", "Hero landing"),
            act("cannonball", "Human cannonball"), act("skydive", "Skydive"), act("fall", "Fall over"), on("firetrail", "Trail of fire", "Run or drive to leave it"), on("lowgrav", "Moon gravity"), on("drunk", "Drunk")])
        add("bodies", "Bodies", [step("shape", "Shape", [0, 1, 2, 3, 4, 5, 6], ["normal", "big head", "tiny head", "big hands", "big feet", "cartoon", "no head"]), on("allshapes", "Everybody else too", "Gives people nearby the same shape"),
            step("ghost", "Ghost", [0, 1, 2], ["off", "see-through", "faint"]), on("become", "Become what I pick", "Pick anyone or any animal in People and animals"), act("becomeaimed", "Become who I look at"), act("myself", "Be myself again")])
        add("crowd", "People around me", [on("followers", "Followers", "People nearby come along"), act("cower", "Everybody down"), act("flee", "Everybody run"), act("domino", "Fall like dominoes"),
            act("launchpeople", "Launch everybody"), act("riot", "Start a riot")])
        add("traffic", "Cars", [on("rainbow", "Rainbow paint"), on("nitro", "Nitro", "Hold shift while driving"), on("bounce", "Bouncing car"), act("roll", "Barrel roll"), act("doors", "Open or shut the doors"),
            on("disco", "Disco traffic", "New colours and lights all the time"), on("repulsor", "Cars keep away", "Pushes vehicles off before they reach you"), act("launchtraffic", "Launch the traffic"), act("blowup", "Blow up the traffic")])
        add("chaos", "Chaos", [act("blackhole", "Black hole"), act("meteors", "Meteor shower"), on("tornado", "Be a tornado", "Whirls people and cars around you"), on("quake", "Earthquake"), on("thunder", "Thunderstorm"),
            on("raincars", "Raining cars"), on("rainpets", "Raining animals"), on("fastdays", "Days fly by")])
        let calm = act("calm", "Everything back to normal", nil, "Ends all of Fun and Sandbox")
        add("fun", "Fun", [page("powers", "Powers"), page("bodies", "Bodies"), page("crowd", "People around me"), page("traffic", "Cars"), page("chaos", "Chaos"),
            step("look", "Picture", [0, 1, 2, 3, 4, 5, 6, 7, 8], ["normal", "b/w", "old film", "comic", "neon", "dream", "cold", "night", "sunset"]), calm])

        // Sandbox.h and what it includes: Gun.h, Build.h, Tricks.h, Games.h. The numbers are theirs. A page's foot has room for about 35 letters.
        add("gun", "Toy gun", [choice("gun", 1, "Throw cars", "Aim, fire, and off goes a car"), choice("gun", 2, "Throw animals", "Aim and fire a whole zoo"), choice("gun", 5, "Bowling balls", "Hold fire and they keep coming"),
            choice("gun", 10, "Make giants", "Every hit makes them bigger"), choice("gun", 16, "Grapple", "Shoot a spot to fly over to it"), choice("gun", 9, "Float away", "What you hit rises into the sky"),
            choice("gun", 6, "Explosions", "Whatever you shoot blows up"), choice("gun", 12, "Glue", "Hit one thing, then where it sticks"), choice("gun", 8, "Freeze", "Shoot to freeze, again to thaw"),
            choice("gun", 17, "Make them dance", "Whoever you hit starts to dance"), choice("gun", 14, "Swap places", "You and what you hit change places"), choice("gun", 3, "Throw people", "Aim and fire, a new face each time"),
            choice("gun", 4, "Throw toys", "Aim and fire things to play with"), choice("gun", 11, "Shrink", "Every hit makes them smaller"), choice("gun", 13, "Copy", "Another one lands beside it"),
            choice("gun", 15, "Take me there", "Shoot a spot to be there at once"), choice("gun", 7, "Paint cars", "Shoot a car for a new colour"), choice("gun", 18, "Make it vanish", "Whatever you hit is gone"),
            choice("gun", 19, "Surprise me", "Something else with every shot")])
        var box = [on("build", "Build mode", "Click places, T turns, Y removes")]
        for g in l?.toys ?? [] {
            add("t:" + g.name, g.name, g.things.map { Entry(id: "toy:" + $0.key, title: $0.name, kind: .act("toy \($0.key) \($0.name)"), about: g.name) })
            box.append(page("t:" + g.name, g.name))
        }
        add("toybox", "Toy box", box)
        add("sets", "Ready-made", [act("setjump", "Stunt jump", nil, "Clear the parked cars and land"), act("setsky", "Road into the sky", nil, "Drive up, over and down again"),
            on("rampkey", "Ramp on a key", "Press T while you drive"), act("setdomino", "Giant dominoes", nil, "Push the first one over"), act("setpyramid", "Exploding pyramid", nil, "One shot sets off every barrel"),
            act("settower", "Tower of cars", nil, "Five cars high"), act("sethay", "Wall of hay", nil, "Drive right through it"), act("setring", "Container arena", nil, "A ring around you with one way out"),
            act("setparty", "Instant party", nil, "Balloons, disco ball and speakers"), act("setramp", "One steep ramp", nil, "Right ahead of you")])
        add("tricks", "Tricks", [act("ride", "Ride what I look at", nil, "WASD and shift, F gets off"), on("stoptime", "Stop time", "Push things now, they fly later"),
            step("mysize", "My size", [0.3, 0.6, 1, 1.5, 2.5, 4], ["tiny", "small", "normal", "big", "huge", "giant"], "From knee-high to house-high"), on("sticky", "Everything sticks to me", "Turn it off and it all flies away"),
            on("rewind", "Rewind", "Hold Z, up to 15 seconds back"), act("clowncar", "Clown car", nil, "Everybody around piles on"), on("airwalk", "Walk on air", "Space goes up, control goes down"),
            on("hornpush", "Mighty horn", "N throws the cars ahead aside"), on("floaty", "Cars weigh nothing", "The ones around you drift off"), on("waterwalk", "Walk on water", "Works for cars too"),
            on("allsizes", "Everybody another size", "Tiny and giant people all around")])
        let sides = ["people", "alligators", "bears", "cougars", "dogs", "police", "bikers", "pigs", "zombies", "cows"], side = sides.indices.map(Double.init)
        add("fight", "Team fight", [step("teama", "First team", side, sides), step("teamb", "Second team", side, sides), step("teamsize", "On each side", [3, 6, 10], ["3", "6", "10"]),
            act("fight", "Start the fight", nil, "They start 25 m apart, ahead of you")])
        add("games", "Games", [act("zombies", "Zombies", nil, "They come at night, in waves"), page("fight", "Team fight"), act("bowling", "Car bowling", nil, "Drive through the big pins"),
            act("lava", "The floor is lava", nil, "Stay up on cars, toys and the like"), act("bombcar", "Bomb in the car", nil, "Stay over 50 km/h or it blows up"),
            step("chaosmode", "Random chaos", [0, 15, 30, 60], ["off", "15 s", "30 s", "60 s"], "How often something new happens"), on("enemies", "Everybody is after me", "Also those who were just walking by"),
            step("guards", "Bodyguards", [0, 2, 4, 8], ["none", "2", "4", "8"], "Armed, and they come along"), act("stopgame", "End the round", nil, "Whichever game is going on")])
        add("sandbox", "Sandbox", [page("gun", "Toy gun"), page("toybox", "Toy box"), page("sets", "Ready-made"), page("tricks", "Tricks"), page("games", "Games"),
            act("undo", "Take back the last toy", nil, "A ready-made set counts as one"), act("cleartoys", "Put every toy away", nil, "Ready-made sets too"), calm])

        func some(_ groups: [Lists.Group]?, _ names: [String], _ n: Int, _ starts: [String] = [""]) -> String {
            var keys: [String] = []
            for g in groups ?? [] where names.contains(g.name) { for t in g.things where starts.contains(where: { $0.isEmpty || t.name.hasPrefix($0) }) { keys.append(t.key) } }
            return keys.shuffled().prefix(n).joined(separator: " ")
        }
        let small = ["Armadillo", "Boar", "Bobcat", "Cat,", "Dog", "Fox", "Goat", "Pig", "Rabbit", "Raccoon", "Sheep", "Cattle", "Opossum", "Alligator, american"]
        cast.append("cast p " + some(l?.people, ["Women", "Men"], 40))
        cast.append("cast c " + some(l?.vehicles, ["Compacts", "Coupes", "Sedans", "Sports cars", "Classics", "Convertibles"], 24))
        cast.append("cast a " + some(l?.people, ["Mammals", "Reptiles"], 24, small))

        for (id, p) in pages { for e in p.rows where byId[e.id] == nil { byId[e.id] = e; if id != "main" || e.id == "page:favourites" { all.append(e) } } }
        all.sort { $0.title < $1.title }
        words = all.map { e in let t = Self.plain(e.title); return (t, t.split(separator: " ")) }
        pages["saved"]!.rows = savedRows()
    }
    private static func plain(_ s: String) -> String {
        s.folding(options: [.diacriticInsensitive, .caseInsensitive], locale: nil).map { $0.isLetter || $0.isNumber ? String($0) : " " }.joined().split(separator: " ").joined(separator: " ")
    }
    private func savedRows() -> [Entry] {
        saved.map { s in
            let w = s.split(separator: " ", maxSplits: 3)
            return Entry(id: "saved:" + s, title: w.count == 4 ? String(w[3]) : s, kind: .act("to " + s), about: "Saved places")
        }
    }
    func entry(_ id: String) -> Entry? { byId[id] ?? (id.hasPrefix("saved:") ? pages["saved"]?.rows.first { $0.id == id } : nil) }

    func find(_ q: String) -> [Entry] {
        let want = Self.plain(q).split(separator: " ")
        guard !want.isEmpty else { return [] }
        let joined = want.joined(separator: " ")
        var hits: [(Int, Int)] = []
        for (i, w) in words.enumerated() {
            guard want.allSatisfy({ q in w.1.contains { $0.hasPrefix(q) } || (q.count > 2 && w.0.contains(q)) }) else { continue }
            var s = w.0 == joined ? 0 : w.0.hasPrefix(joined) ? 1 : w.1.contains { $0.hasPrefix(want[0]) } ? 2 : 3
            // What the menu does comes before the long lists.
            switch all[i].kind { case .act(let l): s = s * 3 + (l.hasPrefix("do ") || l.hasPrefix("dance ") ? 0 : l.hasPrefix("ped ") ? 2 : 1); default: s = s * 3 }
            hits.append((s * 1000 + w.0.count, i))
        }
        return hits.sorted { $0 < $1 }.prefix(80).map { all[$0.1] }
    }

    // MARK: moving about

    var page: String { trail.last! }
    var title: String { typing ? "Search" : pages[page]!.title }
    var selected: Entry? { rows.indices.contains(cursor) ? rows[cursor] : nil }
    func starred(_ e: Entry) -> Bool { favourites.contains(e.id) }

    private func show() {
        if typing { rows = find(query) }
        else if page == "favourites" { rows = favourites.compactMap(entry) }
        else { rows = pages[page]!.rows }
        settle()
    }
    private func settle() {
        cursor = min(max(0, cursor), max(0, rows.count - 1))
        top = min(max(0, min(top, cursor)), max(0, rows.count - visible))
        if cursor >= top + visible { top = cursor - visible + 1 }
    }
    private func move(_ d: Int, wrap: Bool) {
        guard !rows.isEmpty else { return }
        let n = cursor + d
        cursor = wrap ? (n + rows.count) % rows.count : min(max(0, n), rows.count - 1)
        settle()
    }
    private func enter(_ p: String) { at[page] = cursor; trail.append(p); cursor = 0; top = 0; show() }
    private func search(_ on: Bool) {
        if on { at[page] = cursor; query = "" }
        typing = on
        send("typing \(on ? 1 : 0)")
        cursor = on ? 0 : at[page] ?? 0; top = 0
        show()
    }

    func key(_ k: String) {
        guard open else { return }
        switch k {
        case "up": move(-1, wrap: true)
        case "down": move(1, wrap: true)
        case "left", "right":
            let d = k == "left" ? -1 : 1
            if let e = selected, case .step = e.kind { turn(e, d, wrap: false) } else { move(d * visible, wrap: false) }
        case "pick": if let e = selected { pick(e) }
        case "back":
            if typing { if query.isEmpty { search(false) } else { query.removeLast(); cursor = 0; show() } }
            else if trail.count > 1 { trail.removeLast(); cursor = at[page] ?? 0; top = 0; show() }
            else { send("open 0") }
        case "close": if typing { search(false) } else { send("open 0") }
        case "search": search(!typing)
        case "star": if let e = selected { star(e) }
        default: break
        }
    }
    func type(_ c: String) {
        guard open, typing, query.count < 30, !(query.isEmpty && c == " ") else { return }
        query += c; cursor = 0; show()
    }

    private func pick(_ e: Entry) {
        switch e.kind {
        case .page(let p): if typing { search(false) }; enter(p)
        case .act(let line): send(line)
        case .toggle(let t): let v = state[t] == "1" ? "0" : "1"; state[t] = v; send("set \(t) \(v)")
        case .choice(let k, let v): let n = isOn(e) ? "0" : v; state[k] = n; send("set \(k) \(n)")
        case .step: turn(e, 1, wrap: true)
        case .save: send("do where")
        }
    }
    func isOn(_ e: Entry) -> Bool {
        switch e.kind { case .toggle(let t): return state[t] == "1"; case .choice(let k, let v): return state[k] == v; default: return false }
    }
    /// What a value is before the game has said, where that isn't 0.
    private static let normal: [String: Double] = ["power": 1, "traffic": 1, "people": 1, "slowmo": 1, "mysize": 1, "teamb": 1, "teamsize": 6]
    func index(_ e: Entry) -> Int {
        guard case .step(let k, let v, _) = e.kind else { return 0 }
        if k == "time" { return Int(state["clock"]?.prefix(2) ?? "0") ?? 0 }
        let now = Double(state[k] ?? "") ?? Self.normal[k] ?? 0
        return v.indices.min { abs(v[$0] - now) < abs(v[$1] - now) } ?? 0
    }
    private func turn(_ e: Entry, _ d: Int, wrap: Bool) {
        guard case .step(let k, let v, _) = e.kind else { return }
        let n = index(e) + d, i = wrap || k == "time" ? (n + v.count) % v.count : min(max(0, n), v.count - 1)
        if k == "time" { state["clock"] = String(format: "%02d:00", i); send("time \(i)") }
        else { let s = String(format: "%g", v[i]); state[k] = s; send("set \(k) \(s)") }
    }
    private func star(_ e: Entry) {
        if page == "saved", !typing, e.id.hasPrefix("saved:") {  // a saved place: forget it
            saved.removeAll { "saved:" + $0 == e.id }
            store?.set(saved, forKey: "places")
            pages["saved"]!.rows = savedRows()
            favourites.removeAll { $0 == e.id }
            tell("Forgot \(e.title)")
        } else if let i = favourites.firstIndex(of: e.id) { favourites.remove(at: i); tell("Out of favourites") }
        else if e.id != "page:favourites" { favourites.append(e.id); tell("In favourites") }
        store?.set(favourites, forKey: "favourites")
        show()
    }

    // MARK: from the game

    func heard(_ line: String) {
        let w = line.split(separator: " ", maxSplits: 1).map(String.init), rest = w.count > 1 ? w[1] : ""
        switch w.first {
        case "open": open = true; if typing { typing = false }; show(); opened(true)
        case "closed": closed()
        case "key": key(rest)
        case "char": type(rest.isEmpty ? " " : rest)
        case "note": tell(rest)
        case "hud": hud = rest
        case "music": music(rest)
        case "state":
            var s: [String: String] = [:]
            for p in rest.split(separator: " ") { let kv = p.split(separator: "=", maxSplits: 1); if kv.count == 2 { s[String(kv[0])] = String(kv[1]) } }
            if s != state { state = s }
        case "where":
            let n = rest.split(separator: " ").compactMap { Double($0) }
            if n.count == 3 { save(n) }
        case "ethanol": tell("Menu: M, F4, or LB and right", 8)
        default: break
        }
    }
    func closed() {
        guard open else { return }
        open = false
        if typing { typing = false; cursor = at[page] ?? 0; show() }
        opened(false)
    }
    /// The link to the game is gone, and with it whatever ran there.
    func lost() { hud = ""; closed() }
    /// Whether there is anything to see over the game.
    var showing: Bool { open || !note.isEmpty || !hud.isEmpty }
    private func save(_ p: [Double]) {
        let near = spots.min { hypot($0.x - p[0], $0.y - p[1]) < hypot($1.x - p[0], $1.y - p[1]) }
        let base = near.map { hypot($0.x - p[0], $0.y - p[1]) < 60 ? $0.name : "Near " + $0.name } ?? "Place"
        let taken = Set(savedRows().map(\.title))
        var name = base, n = 2
        while taken.contains(name) { name = "\(base) \(n)"; n += 1 }
        saved.append(String(format: "%.2f %.2f %.2f ", p[0], p[1], p[2]) + name)
        store?.set(saved, forKey: "places")
        pages["saved"]!.rows = savedRows()
        tell("Saved: \(name)")
        show()
    }
    func tell(_ t: String, _ seconds: Double = 2.6) {
        note = t
        noteOff?.cancel()
        let w = DispatchWorkItem { [weak self] in self?.note = "" }
        noteOff = w
        DispatchQueue.main.asyncAfter(deadline: .now() + seconds, execute: w)
    }
    /// For pictures of the menu.
    func pretend(_ lines: [String]) { lines.forEach(heard) }
}

// MARK: - The look

private struct DotChevron: View {
    var body: some View {
        Canvas { g, _ in
            for (x, y) in [(0, 0), (1, 1), (2, 2), (1, 3), (0, 4)] { g.fill(Path(ellipseIn: CGRect(x: CGFloat(x) * 2.6, y: CGFloat(y) * 2.6, width: 2.1, height: 2.1)), with: .foreground) }
        }.frame(width: 7.4, height: 12.6)
    }
}

private struct MenuRow: View {
    let entry: Entry, on: Bool, chosen: Bool, starred: Bool, index: Int, showGroup: Bool
    @Environment(\.look) private var look
    private var ink: Color { chosen ? look.paper : look.ink }
    var body: some View {
        HStack(spacing: 8) {
            Text(entry.title).font(.system(size: 14, weight: .medium)).lineLimit(1).truncationMode(.tail)
            if starred { Circle().frame(width: 5, height: 5).opacity(0.6) }
            Spacer(minLength: 8)
            switch entry.kind {
            case .page: DotChevron().opacity(0.6)
            case .toggle, .choice:
                ZStack(alignment: on ? .trailing : .leading) {
                    Capsule(style: .circular).strokeBorder(lineWidth: 1.5).opacity(on ? 1 : 0.4)
                    Circle().frame(width: 10, height: 10).padding(.horizontal, 4).opacity(on ? 1 : 0.4)
                }.frame(width: 32, height: 18)
            case .step(_, let v, let names):
                if v.count <= 8 {
                    HStack(spacing: 4) { ForEach(0..<v.count, id: \.self) { i in Circle().frame(width: i == index ? 7 : 4, height: i == index ? 7 : 4).opacity(i <= index ? 1 : 0.35) } }
                }
                Text(names[index]).font(.system(size: 13, weight: .medium, design: .monospaced)).frame(minWidth: 40, alignment: .trailing)
            case .act, .save:
                if showGroup, entry.listed, !entry.about.isEmpty { Text(entry.about).font(.system(size: 12)).opacity(0.6).lineLimit(1) }
            }
        }
        .foregroundStyle(ink)
        .padding(.horizontal, 14).frame(height: MenuView.rowHeight)
        .background { if chosen { RoundedRectangle(cornerRadius: 12, style: .continuous).fill(look.ink) } }
        .accessibilityElement(children: .combine)
    }
}

struct MenuView: View {
    static let width: CGFloat = 376, rowHeight: CGFloat = 36, frame: CGFloat = 136
    @ObservedObject var menu: MenuModel
    @ObservedObject var choices: Choices
    private var look: Look { Look(white: choices.white) }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if menu.open { panel.transition(.opacity) }
            else {
                if !menu.note.isEmpty { pill(menu.note) }
                if !menu.hud.isEmpty { pill(menu.hud) }
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .environment(\.look, look)
        .animation(.easeOut(duration: 0.12), value: menu.open)
        .animation(.easeOut(duration: 0.12), value: menu.note.isEmpty)
        .animation(.easeOut(duration: 0.12), value: menu.hud.isEmpty)
    }
    private func pill(_ t: String) -> some View {
        Text(t).font(.system(size: 14, weight: .medium)).monospacedDigit().foregroundStyle(look.ink).lineLimit(1).padding(.horizontal, 16).frame(height: 40)
            .background(Capsule(style: .circular).fill(look.paper)).transition(.opacity)
    }

    private var heading: some View {
        let t = menu.title.uppercased(), cols = CGFloat(DotFont.layout(t).cols)
        return DotText(text: t, pitch: min(3.5, 250 / max(1, cols))).foregroundStyle(look.ink)
    }

    private var panel: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .center) {
                if menu.typing && !menu.query.isEmpty {
                    Text(menu.query).font(.system(size: 20, weight: .medium)).foregroundStyle(look.ink).lineLimit(1).truncationMode(.head)
                    Rectangle().fill(look.ink).frame(width: 2, height: 22)
                } else { heading }
                Spacer(minLength: 12)
                Caption(text: menu.state["clock"] ?? "")
            }
            .padding(.horizontal, 14).frame(height: 56)
            if menu.rows.isEmpty {
                Text(empty).font(.system(size: 14)).foregroundStyle(look.ink.opacity(0.6)).padding(.horizontal, 14).frame(height: Self.rowHeight * 2, alignment: .top).padding(.top, 8)
            }
            ForEach(Array(menu.rows.enumerated().dropFirst(menu.top).prefix(menu.visible)), id: \.element.id) { i, e in
                MenuRow(entry: e, on: menu.isOn(e), chosen: i == menu.cursor,
                        starred: menu.page != "favourites" && menu.starred(e), index: menu.index(e), showGroup: menu.typing || menu.page == "favourites")
            }
            HStack {
                Caption(text: foot, strength: menu.note.isEmpty && menu.hud.isEmpty ? 0.6 : 1)
                Spacer(minLength: 12)
                if menu.rows.count > menu.visible { Caption(text: "\(menu.cursor + 1)/\(menu.rows.count)") }
            }
            .padding(.horizontal, 14).frame(height: 44)
        }
        .padding(.horizontal, 8).padding(.vertical, 4)
        .frame(width: Self.width)
        .background(RoundedRectangle(cornerRadius: 24, style: .continuous).fill(look.paper))
        .overlay(RoundedRectangle(cornerRadius: 24, style: .continuous).strokeBorder(look.ink.opacity(0.14), lineWidth: 1))
    }
    private var empty: String {
        if menu.typing { return menu.query.isEmpty ? "Type a car, a weapon, a place or anything the menu does." : "Nothing by that name." }
        return menu.page == "saved" ? "Save this place, one page back, puts the first one here." : "Press F2 on anything to keep it here."
    }
    private var foot: String {
        if !menu.note.isEmpty { return menu.note }
        if !menu.hud.isEmpty { return menu.hud }
        if menu.typing { return "Tab ends the search" }
        if let e = menu.selected, !e.about.isEmpty, !e.listed { return e.about }
        return menu.page == "saved" && !menu.rows.isEmpty ? "Tab search  F2 forget" : "Tab search  F2 favourite"
    }
}

// MARK: - The panel over the game

/// Shows the menu over the game's window without ever taking the keyboard from it.
final class MenuPanel {
    let model = MenuModel(), link = MenuLink(), music = Music()
    private let panel: NSPanel, game: Game
    private var timer: Timer?
    private var gamePid: pid_t?
    private var watches: [NSObjectProtocol] = []
    private var bag: Any?

    init(game: Game, choices: Choices) {
        self.game = game
        panel = NSPanel(contentRect: NSRect(x: 0, y: 0, width: MenuView.width, height: 560), styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        panel.isOpaque = false; panel.backgroundColor = .clear; panel.hasShadow = false
        panel.hidesOnDeactivate = false; panel.ignoresMouseEvents = true; panel.isReleasedWhenClosed = false
        panel.level = NSWindow.Level(rawValue: Int(CGShieldingWindowLevel()) + 1)
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
        let v = NSHostingView(rootView: MenuView(menu: model, choices: choices))
        v.sizingOptions = []
        panel.contentView = v
        link.heard = { [weak self] l in self?.model.heard(l); if !l.hasPrefix("music ") { self?.update() } }
        link.changed = { [weak self] up in guard let self else { return }; if up { self.model.cast.forEach(self.link.send) } else { self.music.heard("off"); self.model.lost(); self.update() } }
        model.send = { [weak self] l in self?.link.send(l) }
        model.music = { [weak self] l in self?.music.heard(l) }
        model.opened = { [weak self] on in if on { self?.place() } }
        bag = game.$phase.combineLatest(game.$suspended).sink { [weak self] _, _ in
            DispatchQueue.main.async { self?.follow(); self?.update() }
        }
        watches.append(NSWorkspace.shared.notificationCenter.addObserver(forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main) { [weak self] _ in self?.update() })
        noteWatch = model.$note.sink { [weak self] _ in DispatchQueue.main.async { self?.update() } }
    }
    private var noteWatch: Any?
    var linked: Bool { link.up }

    /// Looks for the plugin while a game runs.
    private func follow() {
        if game.suspended { panel.orderOut(nil); timer?.invalidate(); timer = nil; return }
        if game.busy, !game.communityRun, !game.openingRun, game.phase != .stopping {
            guard timer == nil else { return }
            let t = Timer(timeInterval: 2, repeats: true) { [weak self] _ in self?.link.tryConnect() }
            t.tolerance = 0.5
            RunLoop.main.add(t, forMode: .common)
            timer = t
        } else {
            timer?.invalidate(); timer = nil
            link.drop()
            gamePid = nil
            if !game.busy && !game.communityRun && !game.openingRun { try? FileManager.default.removeItem(at: Places.menuLink) }
            update()
        }
    }

    /// The top left corner of the game's picture.
    private func place() {
        let pids = Set(Game.gamePids().map(Int.init))
        let list = (CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]) ?? []
        var best = CGRect.zero
        for w in list {
            guard let pid = w[kCGWindowOwnerPID as String] as? Int, pids.contains(pid), let b = w[kCGWindowBounds as String] as? NSDictionary, let r = CGRect(dictionaryRepresentation: b) else { continue }
            if r.width * r.height > best.width * best.height { best = r; gamePid = pid_t(pid) }
        }
        let screens = NSScreen.screens, high = screens.first?.frame.maxY ?? 0
        var area = best.width > 300 ? CGRect(x: best.minX, y: high - best.maxY, width: best.width, height: best.height) : (NSScreen.main ?? screens[0]).frame
        let screen = screens.max { $0.frame.intersection(area).width * $0.frame.intersection(area).height < $1.frame.intersection(area).width * $1.frame.intersection(area).height } ?? screens[0]
        let whole = area.height >= screen.frame.height - 1
        area = area.intersection(screen.frame)
        let notch = whole ? screen.safeAreaInsets.top : 28  // below the notch, or below the window's title bar
        let room = area.height - notch - 48
        model.visible = min(12, max(4, Int((room - 116) / MenuView.rowHeight)))
        let h = 116 + CGFloat(model.visible) * MenuView.rowHeight
        panel.setFrame(NSRect(x: area.minX + 24, y: area.maxY - notch - 24 - h, width: MenuView.width, height: h), display: false)
    }

    private func update() {
        let front = NSWorkspace.shared.frontmostApplication?.processIdentifier
        let want = !game.suspended && link.up && model.showing && (gamePid == nil || front == gamePid || front == getpid())
        if want {
            if !panel.isVisible { if !model.open { place() }; panel.orderFrontRegardless() }
        } else if panel.isVisible { panel.orderOut(nil) }
    }

    /// For checking what is on the panel without a screen recording.
    func picture(_ path: String) {
        guard let v = panel.contentView, let r = v.bitmapImageRepForCachingDisplay(in: v.bounds) else { return }
        v.cacheDisplay(in: v.bounds, to: r)
        try? r.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: path))
    }
    var about: String { "linked=\(link.up) open=\(model.open) shown=\(panel.isVisible) frame=\(panel.frame) pid=\(gamePid ?? -1) page=\(model.page) at=\(model.selected?.title ?? "-") note=\(model.note) hud=\(model.hud) state=\(model.state.filter { $0.value != "0" })" }
}
