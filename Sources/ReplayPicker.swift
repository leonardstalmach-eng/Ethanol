import AppKit

@MainActor
enum ReplayPicker {
    static func choose(current: String? = nil) -> String? {
        guard let url = Bundle.main.url(forResource: "missions_catalog", withExtension: "json"),
              let data = try? Data(contentsOf: url),
              let catalog = try? JSONDecoder().decode(ReplayCatalog.self, from: data),
              catalog.schema == 1 else {
            return unavailable(live: current != nil)
        }
        let entries = catalog.library
        guard !entries.isEmpty else { return unavailable(live: current != nil) }
        return ReplayBrowser(entries, current: current).choose()
    }

    private static func unavailable(live: Bool) -> String? {
        let alert = NSAlert()
        alert.messageText = "Mission catalog unavailable"
        if live {
            alert.informativeText = "Your replay is still running. Reinstall Ethanol later to restore the catalog."
            alert.addButton(withTitle: "Back to game")
            alert.window.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary]
            alert.window.level = .floating
            alert.runModal()
            return nil
        }
        alert.informativeText = "Reinstall Ethanol to restore the catalog. You can still start a fresh prologue."
        alert.addButton(withTitle: "Cancel")
        alert.addButton(withTitle: "Fresh prologue")
        return alert.runModal() == .alertSecondButtonReturn ? "opening" : nil
    }
}

struct ReplayCatalog: Decodable {
    let schema: Int
    let missions: [String: Mission]

    struct Mission: Decodable {
        let script_hash: String
        let title_en: String
        let mission_id: String
        let replay_id: String?
        let replayable: Bool?
        let chapter: Int?
        let category: String
        let checkpoints: [Checkpoint]

        var subtitle: String {
            let part = chapter.map { "Chapter \($0)" } ?? "Other"
            let group = category == "side" ? "Side mission" : category.capitalized
            return "\(part)  ·  \(group)"
        }
    }

    struct Checkpoint: Decodable {
        let ord: Int
        let hash: String
        let name: String
        let label: String?
        let scene: String
        let guide_step: String?
        let playable: Bool?

        var guide: String {
            (guide_step ?? "").replacingOccurrences(of: #"^\d+\.\s*"#, with: "", options: .regularExpression)
                .replacingOccurrences(of: ": ", with: " — ").replacingOccurrences(of: "; ", with: ", ")
        }

        // A guide can describe several adjacent checkpoints. Do not treat
        // a cutscene mentioned only in a guide as an exact scene trigger.
        var sceneCue: Bool {
            let key = name.lowercased()
            return !scene.isEmpty || key.hasSuffix("cs") || key.contains("cutscene") ||
                key.hasPrefix("mcs") || label?.lowercased().contains("cutscene") == true
        }

        var cueName: String? {
            let fields = scene.split(separator: "@").map(String.init)
            guard fields.count >= 4 else { return nil }
            var key = fields[3]
            if key.hasPrefix(fields[2] + "_") { key.removeFirst(fields[2].count + 1) }
            if key == "int" { return "Intro" }
            if key == "ext" { return "Exit" }
            return key.replacingOccurrences(of: #"^(?:mcs|ig)\d+_"#, with: "", options: .regularExpression)
                .replacingOccurrences(of: "_", with: " ").capitalized
        }
    }

    struct Point {
        let ord: Int
        let key: String
        let title: String
        let detail: String
        let cue: Bool
        let search: String

        init(_ value: Checkpoint, script: String) {
            ord = value.ord
            key = "\(script):\(value.hash)".uppercased()
            // The mod documents Backstage as a cutscene even though its label omits CS.
            cue = value.sceneCue || key == "CFBACD79:E8973DF4"
            let guide = value.guide
            var text = value.label ?? ""
            if text.hasSuffix(" cs") { text.removeLast(3) }
            if text.isEmpty {
                text = guide.isEmpty ? value.name.replacingOccurrences(of: "_", with: " ") : guide
            }
            if text.isEmpty { text = ord == 1 ? "Mission start" : "Checkpoint \(ord)" }
            title = text.prefix(1).uppercased() + String(text.dropFirst())
            if key == "72E73A29:33824F3B" {
                detail = "Tested scene  ·  Fishing boat introduction"
            } else if key == "2E193303:4D6BCC60" {
                detail = "Tested scene  ·  Wait at the valet stand for the race intro"
            } else if let scene = value.cueName {
                detail = "Scene cue  ·  " + scene
            } else if !guide.isEmpty && guide.caseInsensitiveCompare(text) != .orderedSame {
                detail = guide
            } else {
                detail = cue ? "Cutscene cue" : (ord == 1 ? "Mission start" : "Checkpoint \(ord)")
            }
            search = ReplayCatalog.normalize([title, detail, guide, value.name, value.scene, key,
                                                "checkpoint \(ord)", cue ? "scene cutscene" : ""].joined(separator: " "))
        }
    }

    struct Entry {
        let mission: Mission
        let points: [Point]
        let search: String
        let subtitle: String
    }

    static func normalize(_ value: String) -> String {
        value.folding(options: [.diacriticInsensitive, .caseInsensitive], locale: .current)
            .replacingOccurrences(of: "_", with: " ")
    }

    static func valid(_ code: String) -> Bool {
        code.utf8.count == 8 && code.utf8.allSatisfy { (48...57).contains($0) || (65...70).contains($0) || (97...102).contains($0) }
    }

    var library: [Entry] {
        let available = missions.values.filter {
            $0.replayable != false && $0.replay_id?.isEmpty == false && Self.valid($0.script_hash)
        }
        let duplicates = Dictionary(grouping: available, by: \.title_en)
        return available.compactMap { mission -> Entry? in
            let points = mission.checkpoints.filter { $0.playable != false && Self.valid($0.hash) }
                .sorted { $0.ord < $1.ord }.map { Point($0, script: mission.script_hash) }
            guard !points.isEmpty else { return nil }
            var subtitle = mission.subtitle
            if (duplicates[mission.title_en]?.count ?? 0) > 1 {
                subtitle += "  ·  " + mission.mission_id.uppercased()
            }
            let search = Self.normalize([mission.title_en, mission.mission_id, mission.script_hash, subtitle].joined(separator: " "))
            return Entry(mission: mission, points: points, search: search, subtitle: subtitle)
        }.sorted { a, b in
            let left = a.mission, right = b.mission
            if left.chapter != right.chapter { return (left.chapter ?? Int.max) < (right.chapter ?? Int.max) }
            if (left.mission_id == "int_prolo") != (right.mission_id == "int_prolo") {
                return left.mission_id == "int_prolo"
            }
            if left.title_en == right.title_en { return left.mission_id < right.mission_id }
            return left.title_en.localizedStandardCompare(right.title_en) == .orderedAscending
        }
    }
}

@MainActor
private final class ReplayRow: NSTableRowView {
    override func drawSelection(in dirtyRect: NSRect) {
        guard isSelected else { return }
        let rect = bounds.insetBy(dx: 4, dy: 2)
        ReplayBrowser.accent.withAlphaComponent(0.13).setFill()
        NSBezierPath(roundedRect: rect, xRadius: 9, yRadius: 9).fill()
        ReplayBrowser.accent.setFill()
        NSBezierPath(roundedRect: NSRect(x: rect.minX + 1, y: rect.midY - 9, width: 3, height: 18),
                     xRadius: 1.5, yRadius: 1.5).fill()
    }
}

@MainActor
private final class ReplayBrowser: NSObject, NSWindowDelegate, NSSearchFieldDelegate, NSTableViewDelegate, NSTableViewDataSource {
    private struct Result {
        let entry: ReplayCatalog.Entry
        let points: [ReplayCatalog.Point]
    }

    static let accent = NSColor(calibratedRed: 0.39, green: 0.87, blue: 0.94, alpha: 1)
    private let entries: [ReplayCatalog.Entry]
    private let activeKey: String?
    private var live: Bool { activeKey != nil }
    private var results: [Result] = []
    private var selection: Result? {
        results.indices.contains(missions.selectedRow) ? results[missions.selectedRow] : nil
    }
    private var point: ReplayCatalog.Point? {
        guard let selection, selection.points.indices.contains(points.selectedRow) else { return nil }
        return selection.points[points.selectedRow]
    }
    private var answer: String?
    private var updating = false
    private let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 966, height: 650),
                                  styleMask: [.titled, .closable, .resizable], backing: .buffered, defer: false)
    private let missions = NSTableView()
    private let points = NSTableView()
    private let search = NSSearchField()
    private let chapter = NSPopUpButton(frame: .zero, pullsDown: false)
    private let scenes = NSButton(checkboxWithTitle: "Scene cues only", target: nil, action: nil)
    private let chooseNext = NSButton(checkboxWithTitle: "Choose next after scene", target: nil, action: nil)
    private let note = NSTextField(labelWithString: "")
    private let count = NSTextField(labelWithString: "")
    private let current = NSTextField(labelWithString: "")
    private let start = NSButton(title: "Play from start", target: nil, action: nil)
    private let play = NSButton(title: "Play checkpoint", target: nil, action: nil)

    init(_ entries: [ReplayCatalog.Entry], current: String?) {
        self.entries = entries
        activeKey = current.map { value in
            value.hasSuffix(":scene") ? String(value.dropLast(6)).uppercased() : value.uppercased()
        }
        super.init()
        chooseNext.state = current?.hasSuffix(":scene") == true ? .on : .off
        setUp()
        filter()
    }

    func choose() -> String? {
        window.center()
        window.initialFirstResponder = search
        NSApp.runModal(for: window)
        window.orderOut(nil)
        return answer
    }

    private func list(_ table: NSTableView, title: String) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.drawsBackground = true
        scroll.backgroundColor = NSColor(white: 0.085, alpha: 1)
        scroll.wantsLayer = true
        scroll.layer?.cornerRadius = 12
        scroll.layer?.masksToBounds = true
        table.setAccessibilityLabel(title)
        table.headerView = nil
        table.style = .fullWidth
        table.backgroundColor = .clear
        table.rowHeight = 53
        table.intercellSpacing = .zero
        table.allowsColumnReordering = false
        table.allowsMultipleSelection = false
        table.allowsEmptySelection = false
        table.columnAutoresizingStyle = .lastColumnOnlyAutoresizingStyle
        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier(title))
        column.resizingMask = .autoresizingMask
        table.addTableColumn(column)
        table.delegate = self
        table.dataSource = self
        scroll.documentView = table
        return scroll
    }

    private func setUp() {
        window.delegate = self
        window.title = live ? "Ethanol  /  Switch replay" : "Ethanol  /  Mission replay"
        if live {
            window.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary]
            window.level = .floating
        }
        window.isReleasedWhenClosed = false
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = NSColor(white: 0.045, alpha: 1)
        window.contentMinSize = NSSize(width: 830, height: 510)
        if let screen = NSScreen.main {
            window.setContentSize(NSSize(width: min(966, screen.visibleFrame.width - 32),
                                         height: min(650, screen.visibleFrame.height - 65)))
        }
        let root = window.contentView!
        let heading = NSTextField(labelWithString: live ? "Switch replay" : "Mission replay")
        heading.font = .systemFont(ofSize: 26, weight: .semibold)
        let total = entries.reduce(0) { $0 + $1.points.count }
        let summary = NSTextField(labelWithString: "\(entries.count) missions   /   \(total.formatted()) checkpoints")
        summary.font = .monospacedSystemFont(ofSize: 11, weight: .medium)
        summary.textColor = Self.accent
        search.placeholderString = "Search missions, checkpoints and scenes"
        search.setAccessibilityLabel("Search missions, checkpoints and scenes")
        search.delegate = self
        search.controlSize = .large
        chapter.setAccessibilityLabel("Chapter")
        chapter.addItem(withTitle: "All chapters")
        for value in Set(entries.compactMap { $0.mission.chapter }).sorted() {
            chapter.addItem(withTitle: "Chapter \(value)")
            chapter.lastItem?.tag = value
        }
        if entries.contains(where: { $0.mission.chapter == nil }) {
            chapter.addItem(withTitle: "Other")
            chapter.lastItem?.tag = -1
        }
        chapter.selectItem(at: 0)
        chapter.target = self
        chapter.action = #selector(filter)
        scenes.target = self
        scenes.action = #selector(filter)
        scenes.toolTip = "Checkpoints with a scene reference or a cutscene name. Some begin in gameplay."
        let left = list(missions, title: "Missions")
        let right = list(points, title: "Checkpoints")
        points.target = self
        points.doubleAction = #selector(playSelected)
        for label in [count, current] {
            label.font = .monospacedSystemFont(ofSize: 11, weight: .medium)
            label.textColor = .secondaryLabelColor
            label.lineBreakMode = .byTruncatingTail
            label.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        }
        let instructions = NSTextField(labelWithString: live
            ? "Switching replaces this replay. Allow about a minute. If your character stands still in free roam, move briefly."
            : "Select Player if prompted. Move briefly if the replay waits in free roam.")
        instructions.font = .systemFont(ofSize: 13, weight: .medium)
        chooseNext.target = self
        chooseNext.action = #selector(updateNote)
        chooseNext.toolTip = "Experimental. Open this picker when the camera returns to gameplay. You can also switch from Missions in Ethanol."
        updateNote()
        note.font = .systemFont(ofSize: 12)
        note.textColor = .secondaryLabelColor
        let credit = NSButton(title: "Dear Diary by githmagl ↗", target: self, action: #selector(openCredit))
        credit.isBordered = false
        credit.attributedTitle = NSAttributedString(string: credit.title, attributes: [
            .font: NSFont.systemFont(ofSize: 12, weight: .medium), .foregroundColor: Self.accent
        ])
        credit.toolTip = "https://github.com/githmagl/dear-diary"
        let opening = NSButton(title: "Fresh prologue", target: self, action: #selector(fresh))
        opening.toolTip = "Play the opening sequence from a new game with separate saves."
        let cancel = NSButton(title: live ? "Back to game" : "Cancel", target: self, action: #selector(cancelReplay))
        cancel.keyEquivalent = "\u{1b}"
        start.target = self
        start.action = #selector(playStart)
        start.toolTip = "Play the selected mission from its first available checkpoint."
        play.target = self
        play.action = #selector(playSelected)
        play.bezelColor = Self.accent
        for button in [opening, cancel, start, play] {
            button.bezelStyle = .rounded
            button.controlSize = .large
            button.setContentCompressionResistancePriority(.required, for: .horizontal)
        }

        let buttons = NSStackView(views: live ? [cancel, start, play] : [opening, cancel, start, play])
        buttons.orientation = .horizontal
        buttons.spacing = 10
        for item: NSView in [heading, summary, search, chapter, scenes, count, current, left, right, instructions, chooseNext, note, credit, buttons] {
            item.translatesAutoresizingMaskIntoConstraints = false
            root.addSubview(item)
        }

        let margin: CGFloat = 24
        NSLayoutConstraint.activate([
            heading.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: margin),
            heading.topAnchor.constraint(equalTo: root.topAnchor, constant: 18),
            summary.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -margin),
            summary.centerYAnchor.constraint(equalTo: heading.centerYAnchor),
            search.topAnchor.constraint(equalTo: heading.bottomAnchor, constant: 15),
            search.leadingAnchor.constraint(equalTo: heading.leadingAnchor),
            search.trailingAnchor.constraint(equalTo: chapter.leadingAnchor, constant: -16),
            chapter.widthAnchor.constraint(equalToConstant: 148),
            chapter.centerYAnchor.constraint(equalTo: search.centerYAnchor),
            chapter.trailingAnchor.constraint(equalTo: scenes.leadingAnchor, constant: -16),
            scenes.centerYAnchor.constraint(equalTo: search.centerYAnchor),
            scenes.trailingAnchor.constraint(equalTo: summary.trailingAnchor),
            count.topAnchor.constraint(equalTo: search.bottomAnchor, constant: 18),
            count.leadingAnchor.constraint(equalTo: left.leadingAnchor, constant: 4),
            count.trailingAnchor.constraint(lessThanOrEqualTo: left.trailingAnchor),
            current.leadingAnchor.constraint(equalTo: right.leadingAnchor, constant: 4),
            current.trailingAnchor.constraint(equalTo: right.trailingAnchor),
            current.centerYAnchor.constraint(equalTo: count.centerYAnchor),
            left.leadingAnchor.constraint(equalTo: heading.leadingAnchor),
            left.topAnchor.constraint(equalTo: count.bottomAnchor, constant: 8),
            left.widthAnchor.constraint(equalTo: root.widthAnchor, multiplier: 0.36),
            right.topAnchor.constraint(equalTo: left.topAnchor),
            right.leadingAnchor.constraint(equalTo: left.trailingAnchor, constant: 12),
            right.trailingAnchor.constraint(equalTo: summary.trailingAnchor),
            right.bottomAnchor.constraint(equalTo: left.bottomAnchor),
            left.bottomAnchor.constraint(equalTo: instructions.topAnchor, constant: -15),
            instructions.leadingAnchor.constraint(equalTo: heading.leadingAnchor),
            chooseNext.trailingAnchor.constraint(equalTo: summary.trailingAnchor),
            chooseNext.centerYAnchor.constraint(equalTo: instructions.centerYAnchor),
            instructions.trailingAnchor.constraint(lessThanOrEqualTo: chooseNext.leadingAnchor, constant: -12),
            instructions.bottomAnchor.constraint(equalTo: note.topAnchor, constant: -3),
            note.leadingAnchor.constraint(equalTo: heading.leadingAnchor),
            note.bottomAnchor.constraint(equalTo: buttons.topAnchor, constant: -18),
            credit.leadingAnchor.constraint(equalTo: heading.leadingAnchor),
            credit.centerYAnchor.constraint(equalTo: buttons.centerYAnchor),
            buttons.trailingAnchor.constraint(equalTo: summary.trailingAnchor),
            buttons.leadingAnchor.constraint(greaterThanOrEqualTo: credit.trailingAnchor, constant: 14),
            buttons.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -18)
        ])
        root.layoutSubtreeIfNeeded()
        missions.sizeLastColumnToFit()
        points.sizeLastColumnToFit()
    }

    func controlTextDidChange(_ obj: Notification) { filter() }

    @objc private func filter() {
        let old = selection?.entry.mission.script_hash ?? activeKey.map { String($0.prefix(8)) }
        let oldKey = point?.key ?? activeKey
        let words = ReplayCatalog.normalize(search.stringValue).split(whereSeparator: { $0.isWhitespace }).map(String.init)
        let part = chapter.selectedItem?.tag ?? 0
        results = entries.compactMap { entry in
            if part != 0 && (entry.mission.chapter ?? -1) != part { return nil }
            let terms = words.filter { !entry.search.contains($0) }
            let matches = entry.points.filter { pt in
                (scenes.state != .on || pt.cue) && terms.allSatisfy { pt.search.contains($0) }
            }
            return matches.isEmpty ? nil : Result(entry: entry, points: matches)
        }
        count.stringValue = results.isEmpty ? "NO MATCHES" : "MISSIONS   /   \(results.count)"
        updating = true
        missions.reloadData()
        if !results.isEmpty {
            let row = results.firstIndex(where: { $0.entry.mission.script_hash == old }) ?? 0
            missions.selectRowIndexes(IndexSet(integer: row), byExtendingSelection: false)
            missions.scrollRowToVisible(row)
        }
        updating = false
        updatePoints(preferred: oldKey)
    }

    private func updatePoints(preferred: String? = nil) {
        updating = true
        points.reloadData()
        if let selection {
            let suffix = selection.points.count == 1 ? "CHECKPOINT" : "CHECKPOINTS"
            current.stringValue = "\(selection.points.count) \(suffix)   /   " + selection.entry.mission.title_en
            current.toolTip = selection.entry.mission.title_en
            let key = preferred ?? activeKey
            let row = selection.points.firstIndex { $0.key == key } ?? 0
            points.selectRowIndexes(IndexSet(integer: row), byExtendingSelection: false)
            points.scrollRowToVisible(row)
        } else {
            current.stringValue = "Try another search or clear the filters."
            current.toolTip = nil
        }
        updating = false
        updateButtons()
    }

    @objc private func updateNote() {
        note.stringValue = chooseNext.state == .on
            ? "This picker reopens when gameplay returns after a detected scene. Autosaves stay separate from Story and Online."
            : "Some checkpoints begin in gameplay. Play continues after the scene. Autosaves stay separate from Story and Online."
    }

    private func updateButtons() {
        let first = selection?.entry.points.first
        start.isEnabled = first != nil
        play.isEnabled = point != nil
        if live {
            play.title = point?.key == activeKey ? "Replay checkpoint" : "Switch checkpoint"
        }
        play.toolTip = point.map { "Play checkpoint \($0.ord)  ·  \($0.title)" }
    }

    func tableViewSelectionDidChange(_ notification: Notification) {
        guard !updating else { return }
        if notification.object as? NSTableView === missions { updatePoints() }
        else { updateButtons() }
    }

    func numberOfRows(in tableView: NSTableView) -> Int {
        tableView === missions ? results.count : (selection?.points.count ?? 0)
    }

    func tableView(_ tableView: NSTableView, rowViewForRow row: Int) -> NSTableRowView? {
        ReplayRow()
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        let title: String, subtitle: String, prefix: String?, cue: Bool
        if tableView === missions {
            guard results.indices.contains(row) else { return nil }
            let result = results[row]
            title = result.entry.mission.title_en
            subtitle = result.entry.subtitle
            prefix = nil
            cue = false
        } else {
            guard let selection, selection.points.indices.contains(row) else { return nil }
            let item = selection.points[row]
            title = item.title
            subtitle = item.detail
            prefix = String(format: "%02d", item.ord)
            cue = item.cue
        }
        let cell = NSTableCellView()
        let primary = NSTextField(labelWithString: title)
        let secondary = NSTextField(labelWithString: subtitle)
        primary.font = .systemFont(ofSize: 14, weight: .semibold)
        secondary.font = .systemFont(ofSize: 12)
        secondary.textColor = cue ? Self.accent : .secondaryLabelColor
        cell.toolTip = title + "\n" + subtitle
        for field in [primary, secondary] {
            field.translatesAutoresizingMaskIntoConstraints = false
            field.lineBreakMode = .byTruncatingTail
            field.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
            cell.addSubview(field)
            field.leadingAnchor.constraint(equalTo: cell.leadingAnchor, constant: prefix == nil ? 16 : 54).isActive = true
            field.trailingAnchor.constraint(equalTo: cell.trailingAnchor, constant: -14).isActive = true
        }
        cell.textField = primary
        primary.centerYAnchor.constraint(equalTo: cell.centerYAnchor, constant: -9).isActive = true
        secondary.centerYAnchor.constraint(equalTo: cell.centerYAnchor, constant: 10).isActive = true
        if let prefix {
            let index = NSTextField(labelWithString: prefix)
            index.font = .monospacedSystemFont(ofSize: 14, weight: .medium)
            index.textColor = cue ? Self.accent : .secondaryLabelColor
            index.setAccessibilityLabel("Checkpoint \(prefix)")
            index.translatesAutoresizingMaskIntoConstraints = false
            cell.addSubview(index)
            index.leadingAnchor.constraint(equalTo: cell.leadingAnchor, constant: 17).isActive = true
            index.centerYAnchor.constraint(equalTo: cell.centerYAnchor).isActive = true
        }
        return cell
    }

    @objc private func openCredit() {
        if let link = URL(string: "https://github.com/githmagl/dear-diary") { NSWorkspace.shared.open(link) }
    }

    private func finish(_ value: String?) {
        answer = value
        NSApp.stopModal(withCode: value == nil ? .cancel : .OK)
    }

    @objc private func fresh() { if !live { finish("opening") } }
    @objc private func cancelReplay() { finish(nil) }
    @objc private func playSelected() {
        guard let point else { return }
        finish(point.key + (chooseNext.state == .on ? ":scene" : ""))
    }
    @objc private func playStart() {
        guard let first = selection?.entry.points.first else { return }
        finish(first.key + (chooseNext.state == .on ? ":scene" : ""))
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        cancelReplay()
        return false
    }
}
