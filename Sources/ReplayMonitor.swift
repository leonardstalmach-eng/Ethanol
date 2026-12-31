import Foundation

/// Follows just one launcher-owned session. Keep the log cursor across selections.
/// The plugin only accepts a replayable catalog pair and an opaque request number.
final class ReplayMonitor {
    let id = UUID().uuidString.lowercased()
    private(set) var selection: String
    private var script: String { String(selection.prefix(8)) }
    private var checkpoint: String { String(selection.dropFirst(9).prefix(8)) }
    private var chooseNext: Bool { selection.hasSuffix(":scene") }
    private var path: URL
    private var offset: UInt64 = 0
    private var partial = ""
    private var confirmed = false
    private var camera = ""
    private var sceneBegan = false
    private var watching = true
    private var ended = false
    private var bridgeReady = false
    private var pending: (token: String, target: String, time: Date, arming: Bool)?
    private(set) var finished = false
    private(set) var wantsPicker = false
    private(set) var notice = "Mission replay · Select Player when prompted"
    var available: Bool { bridgeReady && pending == nil && (confirmed || ended) }
    var changing: Bool { pending != nil }

    private static func valid(_ value: String) -> Bool {
        value.range(of: #"^[A-F0-9]{8}:[A-F0-9]{8}(:scene)?\z"#, options: .regularExpression) != nil
    }
    init?(selection: String, root: URL) {
        guard Self.valid(selection) else { return nil }
        self.selection = selection
        path = root.appendingPathComponent("Runs/\(id)/mods/ViceHook.log")
    }
    func didPresent() { wantsPicker = false }

    @discardableResult
    func request(_ next: String) -> Bool {
        guard available, Self.valid(next) else { return false }
        let folder = path.deletingLastPathComponent().appendingPathComponent("Kerosene/save_diary")
        let destination = folder.appendingPathComponent("ethanol.request")
        let token = String(format: "%08X", UInt32.random(in: 1...UInt32.max))
        do {
            guard folder.resolvingSymlinksInPath().path == folder.path,
                  !((try? destination.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) ?? false)
            else { throw CocoaError(.fileWriteNoPermission) }
            try Data("\(token):\(next.prefix(17))".utf8).write(to: destination, options: .atomic)
            pending = (token, next, Date(), false)
            notice = "Switching mission · Keeping the game open"
            wantsPicker = false
            return true
        } catch { notice = "Couldn’t send the selection · Try Missions again"; return false }
    }
    private func refused() {
        pending = nil
        ended = true
        wantsPicker = false
        notice = "Switch incomplete · Choose another checkpoint"
    }
    func poll() {
        if let p = pending, Date().timeIntervalSince(p.time) > 195 { refused() }
        guard let f = try? FileHandle(forReadingFrom: path) else { return }
        defer { try? f.close() }
        do {
            try f.seek(toOffset: offset)
            if let data = try f.read(upToCount: 131072) {
                offset += UInt64(data.count)
                partial += String(decoding: data, as: UTF8.self)
                let lines = partial.components(separatedBy: "\n")
                partial = String((lines.last ?? "").suffix(2048))
                for line in lines.dropLast() { accept(line) }
            }
        } catch { return }
    }
    func accept(_ line: String) {
        if line.contains("Ethanol live: ready") { bridgeReady = true; return }
        if line.contains("Ethanol picker requested") { if available { wantsPicker = true }; return }
        if let p = pending {
            if line.contains("Ethanol live: refused \(p.token)") || line.contains("Ethanol live: timeout \(p.token)") ||
               line.contains("Ethanol live: worker error") { refused(); return }
            if !p.arming {
                if line.contains("Ethanol live: switching \(p.token)") { notice = "Loading replay save · Game stays open" }
                if line.contains("Ethanol camera scripted") {
                    notice = "Switching · Move briefly if the character is idle in free roam"
                } else if line.contains("Ethanol camera gameplay") {
                    notice = "Switching · Waiting for stable gameplay"
                }
                let pair = p.target.prefix(17).replacingOccurrences(of: ":", with: " ")
                guard line.contains("Ethanol live: arming \(p.token) \(pair)") else { return }
                selection = p.target
                pending?.arming = true
                confirmed = false; ended = false; finished = false; watching = true
                camera = ""; sceneBegan = false
                notice = "Loading selected mission…"
                return
            }
        }
        guard !ended, !finished else { return }
        if line.contains("Ethanol camera ") {
            camera = line.contains("camera scripted") ? "scripted" : line.contains("camera gameplay") ? "gameplay" : ""
            if chooseNext && confirmed && watching {
                if camera == "scripted" { sceneBegan = true; notice = "Scene playing · Picker opens after scene" }
                if camera == "gameplay" && sceneBegan {
                    finished = true; wantsPicker = true
                    notice = "Scene finished · Choose another in Missions"
                }
            }
        }
        guard line.contains("[DearDiary]") else { return }
        if line.contains("native replay: session of \(script) over") {
            ended = true; pending = nil
            notice = confirmed ? "Replay ended · Choose another in Missions" : "Checkpoint could not start · Choose another"
            return
        }
        if !confirmed, line.contains("confirmed restored checkpoint active: script=\(script) "), line.contains(" cp=\(checkpoint) ") {
            confirmed = true; pending = nil
            sceneBegan = chooseNext && camera == "scripted"
            notice = chooseNext ? (sceneBegan ? "Scene playing · Picker opens after scene" : "Checkpoint active · Watching for a scene") : "Mission active · Separate saves · Switch with F9 or Missions"
        } else if confirmed {
            if chooseNext && !sceneBegan && line.contains("auto-recorded mission checkpoint: script=\(script) ") && !line.contains(" cp=\(checkpoint) ") {
                watching = false
                notice = "No scene detected · Choose another in Missions"
            }
        } else if line.contains("waits for the first input") {
            notice = "Move briefly in free roam to start the replay"
        } else if line.contains("armed, waiting") && !line.contains("activeMission=00000000") {
            notice = "Replay waiting · Return to free roam"
        } else if line.contains("native replay: requesting \(script)") {
            notice = "Loading selected mission…"
        } else if line.contains("native replay failed") {
            notice = "Replay failed · Waiting for retry"
        } else if line.contains("native replay: mission started by the hub") {
            notice = "Mission loaded · Checking checkpoint"
        }
    }
}
