import AppKit
import SwiftUI

struct CommunityServer: Identifiable, Equatable, Sendable {
    let address: String, name: String, version: String
    let players: Int, maxPlayers: Int
    let locked: Bool
    let verified: Bool
    var recent: CommunityResult?
    var client: CommunityBuild = .stable
    var available = false
    var id: String { address }
    var joinable: Bool { available && !locked && players < maxPlayers }
    var eligible: Bool { joinable && players > 0 }
    var matching: Bool { version == client.rawValue || (client == .beta && version == "0.4.1-beta.1") }
    var suggested: Bool {
        eligible && verified && (recent == .played || (recent == nil && (client == .beta || CommunityChoice.auto.resolve(version) == .stable)))
    }
    fileprivate var rank: Int {
        if !available { return 6 }
        if suggested { return recent == .played ? 0 : 1 }
        return eligible ? 2 : locked ? 5 : players == maxPlayers ? 4 : 3
    }
    var access: String {
        if locked { return "LOCKED" }
        if players == maxPlayers { return "FULL" }
        if !available { return "MISSING" }
        switch recent {
        case .played: return "PLAYED"
        case .graphics: return "BLOCKED"
        case .maps: return "MAPS"
        case .version: return "VERSION"
        case .declined: return "DECLINED"
        case nil: return "OPEN"
        }
    }
    var note: String? {
        if !available { return client.missing }
        switch recent {
        case .graphics: return "This server rejected the graphics driver required on this Mac."
        case .maps: return "This server requires custom maps from the VI:MP launcher."
        case .declined: return "This server recently declined a join with this client. Check its access requirements."
        case .version: return "This server requested another VI:MP version. Try a different client."
        case .played: return "Joined on this Mac in the last seven days. Single-player mods stay off."
        case nil: return nil
        }
    }
}

// Keep a bad row from hiding the rest of the directory. Never use a server name as a URL.
private struct Directory: Decodable {
    let servers: [Row]
    struct Row: Decodable {
        let listing: Listing?
        init(from decoder: Decoder) { listing = try? Listing(from: decoder) }
    }
    struct Listing: Decodable {
        let name: String, ip: String, version: String?
        let port: Int, players: Int, max_players: Int
        let locked: Bool
        let verified: Bool?
    }
}

final class DirectoryRequest: NSObject, URLSessionTaskDelegate {
    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse, newRequest request: URLRequest,
                    completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }

    static let limit = 1_048_576
    static func fetch() async throws -> [CommunityServer] {
        let url = URL(string: "https://masterlist.vimp.app/servers")!
        return try CommunityServers.parse(await data(from: url))
    }

    static func data(from url: URL) async throws -> Data {
        let config = URLSessionConfiguration.ephemeral
        config.urlCache = nil
        config.urlCredentialStorage = nil
        config.httpShouldSetCookies = false
        config.timeoutIntervalForRequest = 12
        config.timeoutIntervalForResource = 25
        let session = URLSession(configuration: config)
        defer { session.invalidateAndCancel() }
        let (bytes, response) = try await session.bytes(from: url, delegate: DirectoryRequest())
        guard let http = response as? HTTPURLResponse, http.statusCode == 200, http.url == url,
              http.expectedContentLength <= limit else { throw URLError(.badServerResponse) }
        var data = Data()
        for try await byte in bytes {
            guard data.count < limit else { throw URLError(.dataLengthExceedsMaximum) }
            data.append(byte)
        }
        try Task.checkCancellation()
        return data
    }
}

@MainActor
final class CommunityServers: NSObject, ObservableObject, NSWindowDelegate {
    private var window: NSWindow?
    private var request: Task<Void, Never>?
    fileprivate let fasterClient = FasterController()
    @Published fileprivate private(set) var faster = false
    @Published fileprivate private(set) var needsVISetup = false
    @Published fileprivate var rows: [CommunityServer] = []
    @Published fileprivate var selected: String?
    @Published fileprivate var choice: CommunityChoice = .auto
    @Published fileprivate var rememberHistory = CommunityResult.enabled() {
        didSet {
            UserDefaults.standard.set(rememberHistory, forKey: CommunityResult.historyKey)
            route(rows)
            matchSelection()
        }
    }
    @Published fileprivate var query = ""
    @Published fileprivate var notice = ""
    @Published fileprivate var loading = false
    @Published fileprivate var error: String?
    @Published fileprivate var updated: Date?

    /// Only canonical public unicast IPv4 literals and decimal ports can reach the client.
    nonisolated static func validAddress(_ address: String) -> Bool {
        guard address.utf8.count <= 21 else { return false }
        let parts = address.split(separator: ":", omittingEmptySubsequences: false)
        guard parts.count == 2, let port = UInt16(parts[1]), port != 0,
              String(port) == parts[1] else { return false }
        let octets = parts[0].split(separator: ".", omittingEmptySubsequences: false)
        guard octets.count == 4 else { return false }
        let ip = octets.compactMap { UInt8($0) }
        guard ip.count == 4, ip.map(String.init).joined(separator: ".") == parts[0] else { return false }
        switch (ip[0], ip[1], ip[2]) {
        case (0, _, _), (10, _, _), (100, 64...127, _), (127, _, _),
             (169, 254, _), (172, 16...31, _), (192, 0, 0), (192, 0, 2),
             (192, 88, 99), (192, 168, _), (198, 18...19, _), (198, 51, 100),
             (203, 0, 113), (224...255, _, _): return false
        default: return true
        }
    }

    nonisolated static func clean(_ raw: String, limit: Int) -> String {
        var text = ""
        for scalar in raw.unicodeScalars.prefix(limit) {
            switch scalar.properties.generalCategory {
            case .control, .lineSeparator, .paragraphSeparator, .spaceSeparator:
                if !text.isEmpty && text.last != " " { text.append(" ") }
            case .format, .privateUse, .unassigned: continue
            default: text.unicodeScalars.append(scalar)
            }
        }
        return text.trimmingCharacters(in: .whitespaces)
    }

    nonisolated static func parse(_ data: Data) throws -> [CommunityServer] {
        guard data.count <= DirectoryRequest.limit else { throw URLError(.dataLengthExceedsMaximum) }
        let list = try JSONDecoder().decode(Directory.self, from: data)
        var seen = Set<String>(), result: [CommunityServer] = []
        for row in list.servers {
            guard let item = row.listing, (1...65535).contains(item.max_players),
                  (0...item.max_players).contains(item.players) else { continue }
            let address = "\(item.ip):\(item.port)"
            guard validAddress(address), seen.insert(address).inserted else { continue }
            let name = clean(item.name, limit: 96)
            let version = clean(item.version ?? "", limit: 24)
            result.append(CommunityServer(address: address, name: name.isEmpty ? "Unnamed server" : name,
                                          version: version, players: item.players,
                                          maxPlayers: item.max_players, locked: item.locked, verified: item.verified == true))
        }
        if !list.servers.isEmpty && result.isEmpty { throw URLError(.cannotParseResponse) }
        return result
    }

    fileprivate func route(_ servers: [CommunityServer]) {
        let root = CommunityClient.root
        let recent = rememberHistory ? CommunityResult.history(root) : [:]
        let installed = CommunityBuild.allCases.filter { $0.available(in: root) }
        rows = servers.map { server in
            var row = server
            row.client = choice.resolve(row.version)
            row.available = installed.contains(row.client)
            row.recent = CommunityResult.recent(recent, address: row.address, version: row.version, client: row.client)
            return row
        }.sorted { a, b in
            if a.rank != b.rank { return a.rank < b.rank }
            if a.matching != b.matching { return a.matching }
            if a.players != b.players { return a.players > b.players }
            return (a.name, a.address) < (b.name, b.address)
        }
    }

    func show(white: Bool, faster: Bool = false) {
        let picture = CommandLine.arguments.contains("--faster-picture")
        let directoryTest = CommandLine.arguments.contains("--faster-directory-test")
        selectClient(faster: faster || picture || directoryTest)
        if let window {
            if window.isMiniaturized { window.deminiaturize(nil) }
            window.makeKeyAndOrderFront(nil)
            return
        }
        let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 820, height: 640),
                         styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                         backing: .buffered, defer: false)
        w.title = "Ethanol · Online"
        w.titleVisibility = .hidden
        w.titlebarAppearsTransparent = true
        w.isReleasedWhenClosed = false
        w.delegate = self
        for button in [NSWindow.ButtonType.closeButton, .miniaturizeButton, .zoomButton] {
            w.standardWindowButton(button)?.isHidden = true
        }
        w.appearance = NSAppearance(named: white ? .aqua : .darkAqua)
        w.backgroundColor = white ? .white : .black
        w.minSize = NSSize(width: 680, height: 490)
        let host = NSHostingView(rootView: CommunityDirectory(model: self).environment(\.look, Look(white: white)))
        host.sizingOptions = []
        w.contentView = host
        window = w
        fasterClient.onlineWindow = w
        w.center()
        w.makeKeyAndOrderFront(nil)
        if directoryTest {
            fasterClient.browse(test: host)
        } else if picture {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) {
                guard let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds) else { exit(2) }
                host.cacheDisplay(in: host.bounds, to: rep)
                guard let data = rep.representation(using: .png, properties: [:]) else { exit(2) }
                do { try data.write(to: URL(fileURLWithPath: "faster.png")); exit(0) }
                catch { exit(2) }
            }
        }
    }

    fileprivate func selectClient(faster: Bool) {
        let changed = self.faster != faster
        self.faster = faster
        if faster {
            cancelDirectory()
            fasterClient.refresh()
        } else {
            fasterClient.dismissDirectory()
            checkVISetup(reload: changed || window == nil)
        }
    }

    func windowDidBecomeKey(_ notification: Notification) {
        if faster { fasterClient.refresh() }
        else { checkVISetup(reload: false) }
    }

    private func checkVISetup(reload: Bool) {
        let wasMissing = needsVISetup
        needsVISetup = Portable.enabled && !CommandLine.arguments.contains("--directory-test") && !Portable.onlineReady
        if needsVISetup { cancelDirectory() }
        else if reload || wasMissing { refresh() }
    }

    private func cancelDirectory() {
        request?.cancel()
        request = nil
        loading = false
    }

    func windowWillClose(_ notification: Notification) {
        cancelDirectory()
        fasterClient.dismissDirectory()
        fasterClient.onlineWindow = nil
        window = nil
    }

    fileprivate var visible: [CommunityServer] {
        let key = query.trimmingCharacters(in: .whitespacesAndNewlines)
        if key.isEmpty { return rows }
        return rows.filter {
            $0.name.localizedCaseInsensitiveContains(key) || $0.address.contains(key)
                || $0.version.localizedCaseInsensitiveContains(key)
        }
    }

    fileprivate func refresh() {
        guard !loading, !faster, !needsVISetup else { return }
        loading = true
        error = nil
        notice = ""
        request = Task { [weak self] in
            do {
                let servers = try await DirectoryRequest.fetch()
                guard !Task.isCancelled, let self else { return }
                route(servers)
                updated = Date()
                loading = false
                matchSelection()
                if CommandLine.arguments.contains("--directory-test") {
                    let active = rows.filter(\.eligible)
                    let betaCount = rows.filter { $0.client == .beta }.count
                    let legacy = ["server": CommunityResult.Entry(version: "0.4.0", when: Date(), result: .version)]
                    let maps = ["server": CommunityResult.Entry(version: "0.4.0", when: Date(), result: .maps)]
                    guard !rows.isEmpty, selected == rows.first?.id,
                          CommunityChoice.auto.resolve("0.4.1-beta.1") == .beta,
                          CommunityChoice.auto.resolve("0.4.1-beta.2") == .beta,
                          ["0.3.9", "0.4.0", "", "../0.4.1-beta.2"].allSatisfy({ CommunityChoice.auto.resolve($0) == .stable }),
                          CommunityChoice.stable.resolve("0.4.1-beta.2") == .stable,
                          CommunityChoice.beta.resolve("0.4.0") == .beta,
                          CommunityResult.recent(legacy, address: "server", version: "0.4.0", client: .stable) == .version,
                          CommunityResult.recent(legacy, address: "server", version: "0.4.0", client: .beta) == nil,
                          CommunityResult.recent(maps, address: "server", version: "0.4.0", client: .beta) == .maps,
                          rows.allSatisfy({ $0.available || (!$0.suggested && !$0.joinable) }),
                          ["::1", "127.0.0.1:7788", "192.168.0.1:1", "10.0.0.1:23", "8.8.8.8:65536",
                           "1.1.1.1:1;exit"].allSatisfy({ !Self.validAddress($0) }),
                          CommunityClient.connection("[19:00] welcome: we are player 2") == "Joined",
                          CommunityClient.connection("[19:00] connecting: example") != "Joined" else { exit(1) }
                    print("DIRECTORY_PASS servers=\(rows.count) occupiedWithSpace=\(active.count) players=\(rows.reduce(0) { $0 + $1.players })")
                    print("CLIENT_ROUTING_PASS stable=\(rows.count - betaCount) beta=\(betaCount) missing=\(rows.filter { !$0.available }.count)")
                    try await Task.sleep(nanoseconds: 350_000_000)
                    if let view = window?.contentView, let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) {
                        view.cacheDisplay(in: view.bounds, to: rep)
                        try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: "directory.png"))
                    }
                    exit(0)
                }
            } catch {
                if CommandLine.arguments.contains("--directory-test") { print("DIRECTORY_FAIL \(error)"); exit(1) }
                guard !Task.isCancelled else { return }
                self?.error = error is DecodingError || (error as? URLError)?.code == .cannotParseResponse
                    ? "The directory returned an invalid list." : "Couldn’t refresh the directory."
            }
            self?.loading = false
        }
    }

    fileprivate func matchSelection() {
        let list = visible
        if !list.contains(where: { $0.id == selected }) { selected = list.first?.id }
        notice = ""
    }

    fileprivate func copy(_ address: String) {
        guard Self.validAddress(address) else { return }
        let board = NSPasteboard.general
        board.clearContents()
        notice = board.setString(address, forType: .string) ? "Copied" : "Copy failed"
    }
}

@MainActor
private struct CommunityDirectory: View {
    @ObservedObject var model: CommunityServers
    @Environment(\.look) private var look
    @StateObject private var dots = Flag()

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 0) {
                HStack(spacing: 0) {
                    WindowDot(name: "Close", sign: "xmark", action: { NSApp.keyWindow?.close() }, group: dots)
                    WindowDot(name: "Minimize", sign: "minus", action: { NSApp.keyWindow?.miniaturize(nil) }, group: dots)
                }.onHover { dots.on = $0 }
                 .frame(width: 92, alignment: .leading)
                DragArea()
                HStack(spacing: 2) {
                    switchButton("VI:MP", faster: false)
                    switchButton("FasterMP", faster: true)
                }.padding(3).background(look.ink.opacity(0.09), in: Capsule())
                 .accessibilityElement(children: .contain).accessibilityLabel("Multiplayer client")
                DragArea()
                Group {
                    if model.faster || model.needsVISetup {
                        Caption(text: "Online")
                    } else {
                        TextButton(title: "Refresh", help: "Refresh the server list (⌘R)", action: model.refresh)
                            .keyboardShortcut("r", modifiers: .command).disabled(model.loading)
                    }
                }.frame(width: 92, alignment: .trailing)
            }.frame(height: 50)
            if model.faster {
                FasterPanel(model: model.fasterClient)
            } else if model.needsVISetup {
                VStack(spacing: 18) {
                    DotText(text: "SERVERS", pitch: 5)
                    Text("Finish VI:MP setup to browse servers and join from Ethanol.")
                        .font(.system(size: 14)).multilineTextAlignment(.center)
                    pill("Set up VI:MP", enabled: true) { (NSApp.delegate as? AppDelegate)?.openVISetup() }
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(look.ink.opacity(0.06), in: RoundedRectangle(cornerRadius: 22))
                .padding(.top, 8)
            } else {
                directory
            }
        }
        .padding(.horizontal, 24).padding(.bottom, 22)
        .foregroundStyle(look.ink).background(look.paper).tint(look.ink)
        .ignoresSafeArea()
        .onReceive(NotificationCenter.default.publisher(for: CommunityResult.historyChanged)) { _ in
            if !model.faster { model.route(model.rows) }
        }
    }

    private func switchButton(_ title: String, faster: Bool) -> some View {
        let selected = model.faster == faster
        return Button { model.selectClient(faster: faster) } label: {
            Text(title).font(.system(size: 13, weight: .semibold))
                .foregroundStyle(selected ? look.paper : look.ink)
                .frame(width: 106, height: 29)
                .background(selected ? look.ink : Color.clear, in: Capsule())
                .contentShape(Capsule())
        }.buttonStyle(Press()).accessibilityAddTraits(selected ? .isSelected : [])
    }

    private var directory: some View {
        let list = model.visible
        let active = list.filter(\.suggested)
        let current = list.first { $0.id == model.selected }
        return VStack(spacing: 0) {
            HStack(alignment: .bottom) {
                DotText(text: "SERVERS", pitch: 5)
                Spacer()
                Caption(text: "\(list.count) listed   ·   \(list.reduce(0) { $0 + $1.players }) players", strength: 0.9)
            }.padding(.top, 8)
            ScrollViewReader { reader in
                HStack(spacing: 12) {
                    search
                    pill("Find a server", enabled: !active.isEmpty && !model.loading) {
                        let alternatives = active.count > 1 ? active.filter { $0.id != model.selected } : active
                        let preferred = alternatives.filter { $0.recent == .played || $0.matching }
                        let choices = preferred.isEmpty ? alternatives : preferred
                        guard let pick = choices.randomElement() else { return }
                        model.selected = pick.id
                        model.notice = ""
                        reader.scrollTo(pick.id, anchor: .center)
                    }.help("Prefer servers joined recently on this Mac with players and a free spot")
                }.padding(.vertical, 18)
                HStack(spacing: 12) {
                    Caption(text: "Server").frame(maxWidth: .infinity, alignment: .leading)
                    Caption(text: "Version").frame(width: 112, alignment: .leading)
                    Caption(text: "Access").frame(width: 78)
                    Caption(text: "Players").frame(width: 104, alignment: .trailing)
                }.padding(.horizontal, 16).padding(.bottom, 8)
                ScrollView {
                    LazyVStack(spacing: 3) {
                        ForEach(list) { server in
                            row(server, selected: server.id == model.selected)
                        }
                    }
                }.overlay {
                    if list.isEmpty {
                        Text(emptyMessage).font(.system(size: 13, design: .monospaced))
                    }
                }
                .onChange(of: model.query) { _, _ in
                    model.matchSelection()
                    if let id = list.first?.id { reader.scrollTo(id, anchor: .top) }
                }
                .onChange(of: model.choice) { _, _ in
                    if let id = model.selected { reader.scrollTo(id, anchor: .center) }
                }
            }
            HStack {
                Caption(text: statusText, strength: model.error == nil ? 0.6 : 1)
                Spacer()
                if !active.isEmpty { Caption(text: "\(active.count) suggested with players and space") }
            }.padding(.vertical, 12)
            footer(current)
        }
    }

    private var statusText: String {
        if model.loading { return "Loading directory…" }
        let time = model.updated?.formatted(date: .omitted, time: .standard)
        if let error = model.error { return error + (time.map { " Showing \($0)" } ?? "") }
        return time.map { "Updated \($0)" } ?? ""
    }

    private var emptyMessage: String {
        if model.loading { return "Loading servers…" }
        if model.rows.isEmpty { return model.error == nil ? "No servers listed." : "Choose Refresh to try again." }
        return "No results. Try another name, address or version."
    }

    private var search: some View {
        HStack(spacing: 10) {
            Image(systemName: "magnifyingglass").foregroundStyle(look.ink.opacity(0.65))
            TextField("Search name, address or version", text: $model.query)
                .textFieldStyle(.plain).font(.system(size: 13, design: .monospaced))
            if !model.query.isEmpty {
                Button { model.query = "" } label: { Image(systemName: "xmark.circle.fill") }
                    .buttonStyle(.plain).accessibilityLabel("Clear search")
            }
        }.padding(.horizontal, 16).frame(height: 42).background(look.ink.opacity(0.09), in: Capsule())
    }

    private func row(_ server: CommunityServer, selected: Bool) -> some View {
        let ink = selected ? look.paper : look.ink
        return Button {
            model.selected = server.id
            model.notice = ""
        } label: {
            HStack(spacing: 12) {
                Circle().fill(ink.opacity(server.eligible ? 1 : 0.25)).frame(width: 7, height: 7)
                Text(verbatim: server.name).fontWeight(.medium).frame(maxWidth: .infinity, alignment: .leading)
                Text(verbatim: server.version).opacity(0.75).frame(width: 112, alignment: .leading)
                Text(server.access)
                    .font(.system(size: 11, design: .monospaced)).frame(width: 78)
                Text("\(server.players) / \(server.maxPlayers)").frame(width: 104, alignment: .trailing)
            }
            .lineLimit(1).font(.system(size: 12, design: .monospaced)).foregroundStyle(ink)
            .padding(.horizontal, 16).frame(height: 40)
            .background(selected ? look.ink : look.ink.opacity(0.06), in: RoundedRectangle(cornerRadius: 12))
            .contentShape(Rectangle())
        }.buttonStyle(.plain).accessibilityAddTraits(selected ? .isSelected : [])
    }

    private func clientPicker(_ server: CommunityServer?) -> some View {
        HStack(spacing: 12) {
            Caption(text: "Client")
            HStack(spacing: 2) {
                ForEach(CommunityChoice.allCases, id: \.self) { option in
                    let selected = model.choice == option
                    Button {
                        model.choice = option
                        model.route(model.rows)
                        model.notice = ""
                    } label: {
                        Text(option.rawValue.uppercased())
                            .font(.system(size: 11, weight: .semibold, design: .monospaced)).kerning(0.6)
                            .foregroundStyle(selected ? look.paper : look.ink)
                            .padding(.horizontal, 14).frame(height: 28)
                            .background(selected ? look.ink : Color.clear, in: Capsule())
                            .contentShape(Capsule())
                    }.buttonStyle(Press()).accessibilityAddTraits(selected ? .isSelected : [])
                }
            }.padding(3).background(look.ink.opacity(0.09), in: Capsule())
            Spacer(minLength: 0)
            Toggle("Remember servers", isOn: $model.rememberHistory)
                .toggleStyle(.checkbox).font(.system(size: 12))
                .help("Use and save recent join results on this Mac. Turning this off hides existing history and stops new entries.")
            if let server {
                Text(verbatim: "VI:MP  \(server.client.rawValue)")
                    .font(.system(size: 12, weight: .medium, design: .monospaced))
            }
        }.help("Auto selects Beta for 0.4.1 beta 1 and 2, and Stable for other servers.")
    }

    private func footer(_ server: CommunityServer?) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            clientPicker(server)
            HStack(spacing: 10) {
                VStack(alignment: .leading, spacing: 5) {
                    Text(verbatim: server?.name ?? "Select a server").lineLimit(1).truncationMode(.middle)
                    Text(verbatim: server?.address ?? "—").opacity(0.7).textSelection(.enabled)
                }.font(.system(size: 13, weight: .medium, design: .monospaced))
                Spacer(minLength: 0)
                TextButton(title: model.notice.isEmpty ? "Copy address" : model.notice, help: "Copy the selected address") {
                    if let server { model.copy(server.address) }
                }.disabled(server == nil)
                pill(CommunityClient.actionTitle, enabled: server?.joinable == true && !model.loading) {
                    if let server, server.joinable, !model.loading, CommunityServers.validAddress(server.address) {
                        CommunityClient.open(server)
                    }
                }
            }
            if let note = server?.note { Text(note).font(.system(size: 12, weight: .medium)) }
            Text(CommunityClient.explanation).font(.system(size: 12)).opacity(0.75).fixedSize(horizontal: false, vertical: true)
            TimelineView(.periodic(from: .now, by: 2)) { _ in
                let status = CommunityClient.status
                if !status.isEmpty {
                    Text(verbatim: status).font(.system(size: 12, weight: .medium, design: .monospaced))
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }.padding(16).background(look.ink.opacity(0.08), in: RoundedRectangle(cornerRadius: 22))
    }

    private func pill(_ title: String, enabled: Bool, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Text(title.uppercased()).font(.system(size: 12, weight: .semibold, design: .monospaced))
                .kerning(0.6).lineLimit(1).foregroundStyle(look.paper)
                .padding(.horizontal, 22).frame(height: 42).background(look.ink, in: Capsule())
                .contentShape(Capsule())
        }.buttonStyle(Press()).disabled(!enabled).opacity(enabled ? 1 : 0.35)
    }
}
