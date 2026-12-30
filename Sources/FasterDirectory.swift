import AppKit
import SwiftUI

struct FasterServer: Identifiable, Equatable, Sendable {
    let name: String, address: String, fingerprint: String, mode: String
    let players: Int, maxPlayers: Int
    var id: String { address }
    var joinable: Bool { players < maxPlayers }
    var target: String { "\(address) \(fingerprint) \(mode)" }
    var rank: Int { !joinable ? 2 : players > 0 ? 0 : 1 }
}

enum FasterDirectory {
    // Read only the number of array entries. Discard icons and individual player details.
    private struct Reply: Decodable { let servers: [Row] }
    private struct Row: Decodable {
        let listing: Listing?
        init(from decoder: Decoder) { listing = try? Listing(from: decoder) }
    }
    private struct Count: Decodable {
        let value: Int
        init(from decoder: Decoder) throws {
            value = try decoder.unkeyedContainer().count ?? -1
        }
    }
    private struct Listing: Decodable {
        let name: String, join: String, fingerprint: String
        let version: Int, port: Int, max_players: Int
        let players: Count
    }

    static func parse(_ data: Data) throws -> [FasterServer] {
        guard data.count <= DirectoryRequest.limit else { throw URLError(.dataLengthExceedsMaximum) }
        let reply = try JSONDecoder().decode(Reply.self, from: data)
        var seen = Set<String>(), result = [FasterServer]()
        for row in reply.servers {
            guard let item = row.listing, item.version == 11,
                  CommunityServers.validAddress(item.join), item.join.hasSuffix(":\(item.port)"),
                  (1...65535).contains(item.max_players), (0...item.max_players).contains(item.players.value),
                  item.fingerprint.utf8.count == 64, item.fingerprint.allSatisfy({ $0.isASCII && $0.isHexDigit }),
                  seen.insert(item.join).inserted else { continue }
            let name = CommunityServers.clean(item.name, limit: 96)
            let lower = item.name.lowercased()
            let mode = lower.hasSuffix(" (free roam)") ? "free" : lower.hasSuffix(" (story mode)") ? "story" : "any"
            result.append(FasterServer(name: name.isEmpty ? "Unnamed server" : name, address: item.join,
                                       fingerprint: item.fingerprint.lowercased(), mode: mode,
                                       players: item.players.value, maxPlayers: item.max_players))
        }
        return result.sorted {
            if $0.rank != $1.rank { return $0.rank < $1.rank }
            if $0.players != $1.players { return $0.players > $1.players }
            return ($0.name, $0.address) < ($1.name, $1.address)
        }
    }

    static func load() async throws -> [FasterServer] {
        let data = try await DirectoryRequest.data(from: URL(string: "https://fastermp.app/api/servers")!)
        return try parse(data)
    }

    @MainActor static func capture(_ view: NSView, rows: [FasterServer]) async throws {
        guard !rows.isEmpty else { throw URLError(.cannotParseResponse) }
        try await Task.sleep(nanoseconds: 400_000_000)
        let active = rows.filter { $0.joinable && $0.players > 0 }.count
        let counts = "FASTER_DIRECTORY_PASS servers=\(rows.count) occupiedWithSpace=\(active) players=\(rows.reduce(0) { $0 + $1.players })"
        guard let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { exit(2) }
        view.cacheDisplay(in: view.bounds, to: rep)
        guard let data = rep.representation(using: .png, properties: [:]) else { exit(2) }
        try data.write(to: URL(fileURLWithPath: "faster-directory.png"))
        try counts.write(to: URL(fileURLWithPath: "faster-directory.txt"), atomically: true, encoding: .utf8)
        print(counts)
        exit(0)
    }
}

@MainActor
struct FasterBrowser: View {
    @ObservedObject var model: FasterController
    @Environment(\.look) private var look

    var body: some View {
        let rows = model.rows ?? []
        let key = model.query.trimmingCharacters(in: .whitespacesAndNewlines)
        let visible = key.isEmpty ? rows : rows.filter { $0.name.localizedCaseInsensitiveContains(key) || $0.address.contains(key) }
        return VStack(spacing: 10) {
            HStack(spacing: 10) {
                TextButton(title: "Back", help: "Close the FasterMP list", action: model.dismissDirectory)
                HStack {
                    Image(systemName: "magnifyingglass").opacity(0.65)
                    TextField("Search name or address", text: $model.query)
                        .textFieldStyle(.plain).font(.system(size: 13, design: .monospaced))
                    if !model.query.isEmpty {
                        Button { model.query = "" } label: { Image(systemName: "xmark.circle.fill") }
                            .buttonStyle(.plain).accessibilityLabel("Clear search")
                    }
                }.padding(.horizontal, 16).frame(height: 40).background(look.ink.opacity(0.09), in: Capsule())
                TextButton(title: "Refresh", help: "Refresh FasterMP servers") { model.browse() }
                    .keyboardShortcut("r", modifiers: .command).disabled(model.loading)
            }
            HStack {
                Caption(text: "\(visible.count) listed  ·  Public IPv4  ·  Protocol 11")
                Spacer()
                Caption(text: "Players")
            }.padding(.horizontal, 16)
            ScrollView {
                LazyVStack(spacing: 3) {
                    ForEach(visible) { server in row(server) }
                }
            }
            .overlay {
                if model.loading { ProgressView().controlSize(.small) }
                else if visible.isEmpty {
                    Text(model.directoryError ?? (rows.isEmpty ? "No compatible listings." : "No results. Try another name."))
                        .font(.system(size: 13, design: .monospaced))
                }
            }
            .onChange(of: model.query) { _, _ in model.selected = nil }
        }
    }

    private func row(_ server: FasterServer) -> some View {
        let selected = server == model.selected
        let ink = selected ? look.paper : look.ink
        return Button {
            model.selected = selected ? nil : server
        } label: {
            HStack(spacing: 12) {
                Circle().fill(ink.opacity(server.rank == 0 ? 1 : 0.25)).frame(width: 7, height: 7)
                Text(verbatim: server.name).fontWeight(.medium).frame(maxWidth: .infinity, alignment: .leading)
                Text(verbatim: server.address).opacity(0.72)
                Text(server.joinable ? "\(server.players) / \(server.maxPlayers)" : "FULL")
                    .frame(width: 90, alignment: .trailing)
            }.font(.system(size: 12, design: .monospaced)).lineLimit(1).foregroundStyle(ink)
            .padding(.horizontal, 16).frame(height: 40)
            .background(selected ? look.ink : look.ink.opacity(0.06), in: RoundedRectangle(cornerRadius: 12))
            .contentShape(Rectangle())
        }.buttonStyle(.plain).disabled(!server.joinable)
         .accessibilityAddTraits(selected ? .isSelected : [])
    }
}
