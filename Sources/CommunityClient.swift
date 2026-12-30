import AppKit
import Darwin

enum OnlineName {
    static let key = "onlinePlayerName"

    static func validated(_ value: String) -> String? {
        let name = value.trimmingCharacters(in: .whitespacesAndNewlines)
        return name.range(of: #"^[a-zA-Z0-9_-]{2,20}$"#, options: .regularExpression) == nil ? nil : name
    }

    static func save(_ player: String, remember: Bool, in defaults: UserDefaults = .standard) {
        if remember, let name = validated(player) { defaults.set(name, forKey: key) }
        else { defaults.removeObject(forKey: key) }
    }

    static func suggested(in defaults: UserDefaults = .standard) -> String {
        defaults.string(forKey: key).flatMap(validated) ?? "Player\(Int.random(in: 1000...9999))"
    }
}

/// Existing aliases stay out of the visible text field until explicitly revealed.
private final class AliasEntry: NSObject {
    let field = NSTextField(string: "")
    let remember = NSButton(checkboxWithTitle: "Remember name on this Mac", target: nil, action: nil)
    private let saved: String?
    var value: String { field.stringValue.isEmpty ? (saved ?? "") : field.stringValue }

    init(defaults: UserDefaults) {
        saved = defaults.string(forKey: OnlineName.key).flatMap(OnlineName.validated)
        super.init()
        field.placeholderString = saved == nil ? "Public name" : "Use saved name (hidden)"
        if saved == nil { field.stringValue = OnlineName.suggested(in: defaults) }
        remember.state = saved == nil ? .off : .on
        remember.toolTip = "Uncheck and confirm a join to forget the launcher’s saved name. Online logs can still contain it."
    }
    func accessory() -> NSView {
        let view = NSView(frame: NSRect(x: 0, y: 0, width: 310, height: 62))
        field.frame = NSRect(x: 0, y: 34, width: saved == nil ? 310 : 232, height: 25)
        view.addSubview(field)
        if saved != nil {
            let reveal = NSButton(title: "Show", target: self, action: #selector(revealName(_:)))
            reveal.frame = NSRect(x: 234, y: 30, width: 76, height: 32)
            view.addSubview(reveal)
        }
        remember.frame = NSRect(x: 0, y: 3, width: 305, height: 23)
        view.addSubview(remember)
        return view
    }
    @objc private func revealName(_ button: NSButton) {
        guard let saved else { return }
        if field.stringValue == saved {
            field.stringValue = ""
            button.title = "Show"
        } else if field.stringValue.isEmpty {
            field.stringValue = saved
            button.title = "Hide"
        } else { field.selectText(nil) }
    }
}

// Only these local releases may reach the Python launcher. Server metadata
// selects a release in Auto mode but is never a path or a command argument.
enum CommunityBuild: String, CaseIterable, Sendable {
    case stable = "0.4.0", beta = "0.4.1-beta.2"

    func available(in root: URL) -> Bool {
        let directory = root.appendingPathComponent(rawValue + "/windows")
        return ["vimp.asi", "ViceHook.dll", "vimp.exe"].allSatisfy {
            FileManager.default.isReadableFile(atPath: directory.appendingPathComponent($0).path)
        }
    }

    var title: String { self == .beta ? "Beta" : "Stable" }
    var missing: String { "VI:MP \(rawValue) is missing on this Mac. Choose another client or refresh after installing it." }
}

enum CommunityChoice: String, CaseIterable {
    case auto = "Auto", stable = "Stable", beta = "Beta"

    func resolve(_ server: String) -> CommunityBuild {
        switch self {
        case .stable: return .stable
        case .beta: return .beta
        case .auto: return server == "0.4.1-beta.1" || server == CommunityBuild.beta.rawValue ? .beta : .stable
        }
    }
}

/// No game or external client is started by listing or selecting a server.
@MainActor
enum CommunityClient {
    static let actionTitle = "Join"
    static let explanation = "VI:MP only  ·  Single-player mods and voice off  ·  Press Return or A on the game’s start screen."
    static let root = Places.home.appendingPathComponent("Library/Application Support/Ethanol/VI-MP")
    private static var current: CommunitySession?

    static func open(_ server: CommunityServer) {
        let address = server.address
        guard CommunityServers.validAddress(address), let app = NSApp.delegate as? AppDelegate else { return }
        app.game.look()
        if app.game.busy {
            let alert = NSAlert()
            alert.messageText = "Close your current game before joining."
            alert.runModal()
            return
        }
        let client = server.client
        guard client.available(in: root) else {
            let alert = NSAlert()
            alert.messageText = client.missing
            alert.runModal()
            return
        }
        let managed = Portable.metalOnline
        let dialog = NSAlert()
        dialog.messageText = "Join \(address)?"
        dialog.informativeText = """
        VI:MP \(client.rawValue) · \(client.title)\(managed ? " · WinMac preview" : "")

        Single-player mods stay off. VI:MP runs under Wine and shows server menus with WebKit. The server sees your IP and player name and can send scripts. Join only servers you trust.

        Choose a public name using 2–20 letters, numbers, underscores or hyphens. Leave a hidden saved name unchanged to use it, or type another name.
        """
        let entry = AliasEntry(defaults: .standard)
        dialog.accessoryView = entry.accessory()
        dialog.addButton(withTitle: "Join server")
        dialog.addButton(withTitle: "Cancel")
        dialog.window.initialFirstResponder = entry.field
        guard dialog.runModal() == .alertFirstButtonReturn else { return }
        guard let player = OnlineName.validated(entry.value) else {
            let alert = NSAlert()
            alert.messageText = "Use 2–20 letters, numbers, hyphens or underscores."
            alert.runModal()
            return
        }
        let id = UUID().uuidString
        guard let join = OnlineLaunch(layer: managed ? MetalStory.root : Places.layer, address: address, player: player, session: id,
                                      client: client, display: app.choices.onlineDisplayOptions) else { return }
        OnlineName.save(player, remember: entry.remember.state == .on)
        let folder = root.appendingPathComponent("Sessions/\(id)")
        let prefix = managed ? MetalStory.profile(root: MetalStory.root, online: true) : root.appendingPathComponent("free-prefix")
        let roaming = prefix.appendingPathComponent("drive_c/users").appendingPathComponent(NSUserName())
            .appendingPathComponent("AppData/Roaming/ViMP/client")
        let logs = [folder.appendingPathComponent("mods"), roaming].flatMap { dir in
            ["vimp-\(player).log", "vimp.log"].map { dir.appendingPathComponent($0) }
        }
        // Snapshot shared files before starting the process. A prior welcome must never count.
        let remember = CommunityResult.enabled()
        current = CommunitySession(logs: logs) { result in
            guard remember && CommunityResult.enabled() else { return }
            CommunityResult.save(result, address: address, version: server.version, client: client, root: CommunityClient.root)
        }
        app.game.start(managed ? app.choices.options : [], community: join)
    }

    nonisolated static func connection(_ log: String) -> String {
        var state = CommunityProgress()
        for line in log.split(whereSeparator: \.isNewline) { state.accept(String(line)) }
        return state.label
    }

    static var status: String {
        guard let current, let app = NSApp.delegate as? AppDelegate else { return "" }
        let game = app.game
        if game.busy && !game.communityRun { return "" }
        if case .stopping = game.phase { return "Leaving multiplayer" }
        if case .failed(let reason) = game.phase {
            return current.status(running: false, error: reason)
        }
        return current.status(running: game.busy)
    }
}

// Short-lived local evidence for the same endpoint and version, never a server-provided badge.
enum CommunityResult: String, Codable {
    case played, graphics, maps, version, declined
    static let historyKey = "rememberServerHistory"
    static func enabled(in defaults: UserDefaults = .standard) -> Bool {
        defaults.bool(forKey: historyKey) && !CommandLine.arguments.contains("--directory-test")
    }
    static let historyChanged = Notification.Name("Ethanol.communityHistoryChanged")
    struct Entry: Codable {
        let version: String, when: Date, result: CommunityResult
    }

    static func history(_ root: URL) -> [String: Entry] {
        let file = root.appendingPathComponent("recent-servers.json")
        guard let data = try? Data(contentsOf: file), data.count <= 131072,
              let found = try? JSONDecoder().decode([String: Entry].self, from: data) else { return [:] }
        return found.filter { (0...604800).contains(-$0.value.when.timeIntervalSinceNow) }
    }

    // Older versions saved Stable results under the bare address. Graphics
    // and map restrictions also apply to other clients on the same server.
    static func recent(_ records: [String: Entry], address: String, version: String, client: CommunityBuild) -> Self? {
        if let shared = records[address], shared.version == version,
           shared.result == .graphics || shared.result == .maps { return shared.result }
        let entry = records[address + "|" + client.rawValue] ?? (client == .stable ? records[address] : nil)
        return entry?.version == version ? entry?.result : nil
    }

    static func save(_ result: Self, address: String, version: String, client: CommunityBuild, root: URL) {
        var records = history(root)
        let entry = Entry(version: version, when: Date(), result: result)
        if result == .graphics || result == .maps {
            records[address] = entry
            for build in CommunityBuild.allCases { records.removeValue(forKey: address + "|" + build.rawValue) }
        } else {
            if result == .played, let prior = records[address], prior.result == .graphics || prior.result == .maps {
                records.removeValue(forKey: address)
            }
            records[address + "|" + client.rawValue] = entry
        }
        if records.count > 256, let oldest = records.min(by: { $0.value.when < $1.value.when }) {
            records[oldest.key] = nil
        }
        do {
            try JSONEncoder().encode(records).write(to: root.appendingPathComponent("recent-servers.json"), options: .atomic)
            // Progress may be read from SwiftUI's TimelineView during layout.
            DispatchQueue.main.async { NotificationCenter.default.post(name: historyChanged, object: nil) }
        } catch { return }
    }
}

/// Only local client status lines are meaningful. Do not echo chat or arbitrary server errors.
private struct CommunityProgress {
    private static let timestamp = try! NSRegularExpression(
        pattern: #"^\[(?:[01][0-9]|2[0-3]):[0-5][0-9](?::[0-5][0-9](?:\.[0-9]{3})?)?(?: s[0-9]+\.[0-9]{3})?\] "#)
    var label = "Waiting for VI:MP"
    var firstSeen: Date?
    var lastFailure: String?
    var welcomed = false
    var result: CommunityResult?
    private var spawned = false
    private var noSpawn = false
    private var joinedLabel: String { noSpawn ? "Joined · No freeroam spawn" : "Joined" }
    private var packetsAfterSpawn = 0
    private var pageClosed = false

    mutating func accept(_ line: String) {
        guard line.hasPrefix("["), line.utf8.count <= 4096,
              let stamp = Self.timestamp.firstMatch(in: line, range: NSRange(line.startIndex..., in: line)),
              let range = Range(stamp.range, in: line) else { return }
        let text = line[range.upperBound...]
        let welcome = "welcome: we are player "
        // The server description can arrive just before the welcome. Never show
        // server-supplied names, and never treat a missing spawn as an entry.
        if text.hasPrefix("freeroam: server ") {
            noSpawn = text.hasSuffix(", no spawn point")
            if welcomed && !spawned && !pageClosed && lastFailure == nil { label = joinedLabel }
            return
        }
        if text.hasPrefix(welcome) {
            let id = text.dropFirst(welcome.count)
            guard let number = UInt16(id), number > 0, String(number) == id else { return }
            welcomed = true
            spawned = false
            pageClosed = false
            packetsAfterSpawn = 0
            lastFailure = nil
            label = joinedLabel
        } else if text.hasPrefix("refused: ") {
            let reason = text.dropFirst("refused: ".count)
            if (reason.hasPrefix("Files not allowed on this server:") ||
                reason.hasPrefix("This server checks the game's program files and does not take:")),
                reason.contains("d3d12_eb_shim.dll") {
                result = .graphics
                label = "Server blocks the Mac graphics driver"
            } else if reason.hasPrefix("This server streams custom models and maps.") {
                result = .maps
                label = "Server requires map downloads from the VI:MP launcher"
            } else if reason.hasPrefix("This server runs VI:MP ") || reason.hasPrefix("Update VI:MP to ") {
                result = .version
                label = "Server requires a different VI:MP version"
            } else {
                result = .declined
                label = "Server declined the connection"
            }
            lastFailure = label
        } else if text.hasPrefix("the server has sent nothing for "), text.hasSuffix("s: joining again") {
            label = "Reconnecting"
            lastFailure = "Server stopped responding"
        } else if text.hasPrefix("disconnected: ") || text.hasPrefix("net: disconnected: ") || text.hasPrefix("connection failed: ") {
            guard lastFailure == nil else { return }
            label = "Disconnected"
            lastFailure = label
        } else if text.hasPrefix("connecting: ") {
            noSpawn = false
            label = welcomed ? "Reconnecting" : "Connecting"
        } else if welcomed && lastFailure == nil {
            if text == "nui: the page window went away" {
                pageClosed = true
                label = "Connected · Server menu closed unexpectedly"
            } else if text == "nui: the page window is ready" {
                pageClosed = false
                label = spawned ? "In game" : joinedLabel
            } else if text.hasPrefix("freeroam: at the spawn point (try ") {
                spawned = true
                if !pageClosed { label = "In game" }
            } else if spawned, !pageClosed, text.hasPrefix("net: sent "), text.contains("), got "),
                      !text.contains("), got 0 ") {
                packetsAfterSpawn += 1
                if packetsAfterSpawn >= 5 { result = .played }
            }
        } else if !text.hasPrefix("build: vimp.asi ") {
            return
        }
        if firstSeen == nil { firstSeen = Date() }
    }
}

/// Keep a cursor and partial line for each candidate. The first log with actual connection
/// events takes precedence over a file that only records the mod loading.
final class CommunitySession {
    private let logs: [ClientLog], started = Date()
    private var ended: String?
    private var saved: CommunityResult?
    private let remember: (CommunityResult) -> Void

    init(logs: [URL], remember: @escaping (CommunityResult) -> Void = { _ in }) {
        self.logs = logs.map(ClientLog.init)
        self.remember = remember
    }

    func status(running: Bool, error: String? = nil) -> String {
        if let ended { return ended }
        for log in logs { log.update(final: !running) }
        let progress = logs.first { $0.progress.label != "Waiting for VI:MP" }?.progress
            ?? logs.first { $0.progress.firstSeen != nil }?.progress ?? CommunityProgress()
        if let result = progress.result, saved != result {
            remember(result)
            saved = result
        }
        if !running {
            // The browser may have been closed for the whole run. Wait for the final
            // messages before retaining an outcome, even when the log spans many reads.
            if logs.contains(where: \.hasMore) { return "Reading final multiplayer status" }
            let result = progress.lastFailure ?? error
                ?? (progress.welcomed ? "Multiplayer session ended" : "Game closed before the server confirmed a join")
            ended = result
            return result
        }
        var label = progress.label
        if let first = progress.firstSeen {
            if !progress.welcomed && progress.lastFailure == nil && Date().timeIntervalSince(first) >= 75 {
                label = "Waiting for the server · Check the game window"
            }
        } else {
            label = Date().timeIntervalSince(started) >= 180 ? "Still loading · Check the game window" : "Starting VI:MP"
        }
        return label
    }

    private final class ClientLog {
        let url: URL
        var progress = CommunityProgress()
        var hasMore = false
        private var offset: UInt64 = 0
        private var anchor = Data(), partial = Data()
        private var skipping = false

        init(_ url: URL) {
            self.url = url
            update(baseline: true)
        }

        func update(baseline: Bool = false, final: Bool = false) {
            hasMore = false
            let fd = Darwin.open(url.path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)
            guard fd >= 0 else { return }
            let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
            defer { try? handle.close() }
            var info = stat()
            guard fstat(fd, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG, info.st_size >= 0 else { return }
            let size = UInt64(info.st_size)
            do {
                if baseline {
                    offset = size
                    try handle.seek(toOffset: size - min(size, 64))
                    if size > 0 { anchor = try handle.read(upToCount: Int(min(size, 64))) ?? Data() }
                    skipping = offset > 0 && anchor.last != 10
                    return
                }
                // A truncation can already have grown past the old offset between polls.
                var replaced = size < offset
                if !replaced && !anchor.isEmpty {
                    try handle.seek(toOffset: offset - UInt64(anchor.count))
                    replaced = try handle.read(upToCount: anchor.count) != anchor
                }
                if replaced {
                    offset = 0
                    anchor.removeAll()
                    partial.removeAll()
                    skipping = false
                }
                try handle.seek(toOffset: offset)
                // Bound work on the UI thread, continuing from this position on the next poll.
                let count = Int(min(size - offset, 131072))
                if count > 0, let data = try handle.read(upToCount: count) {
                    for byte in data {
                        if byte == 10 {
                            finishLine()
                        } else if partial.count >= 4096 {
                            skipping = true
                        } else if !skipping { partial.append(byte) }
                    }
                    offset += UInt64(data.count)
                    anchor.append(data.suffix(64))
                    anchor = Data(anchor.suffix(64))
                }
                hasMore = offset < size
                if final && offset == size && !partial.isEmpty { finishLine() }
            } catch { return }
        }

        private func finishLine() {
            if !skipping && partial.first == 91 {
                if partial.last == 13 { partial.removeLast() }
                progress.accept(String(decoding: partial, as: UTF8.self))
            }
            partial.removeAll(keepingCapacity: true)
            skipping = false
        }
    }
}
