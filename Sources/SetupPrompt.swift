import AppKit
import SwiftUI

/// The clipboard is a handoff to an assistant the player chooses. Describe
/// checks with fixed phrases and known archive names, never paths or logs.
enum SetupPrompt {
    private static let limits = """
    Keep my files local and intact. Leave sign-in, licenses and approvals to me. Never launch the game or join a server. Report any blocked step without private details.
    """

    static func local(engineFound: Bool) -> String {
        let task = engineFound ? "Check that Game Files lists my archives, then return to the launcher." :
            "Help me locate my existing engine folder. Leave Choose Folder to me because it immediately launches the game."
        return "Help me check the local edition of Ethanol on my Mac. \(task)\n\(limits)"
    }

    static func standalone(folder: URL?, game: URL? = nil, runtime: Bool = false, image: Bool = false,
                           clients: Bool = false, profile: Bool = false, wantsOnline: Bool = false,
                           python: Bool = true, engine: Bool = true, filesOnly: Bool = false, autoEngine: Bool = false, toolkit3: Bool = false) -> String {
        let mode = filesOnly ? "Files" : wantsOnline ? "Online" : "Story"
        var steps = [
            "Help me finish Ethanol setup on my Mac. Open File → Setup (⌘,) → \(mode). Complete each remaining step or guide me through it.",
            limits
        ]
        if !python {
            steps.append("Python is missing. Check the bundled copy or use Python 3.12–3.14 for a source build, then reopen Ethanol.")
        }
        if let folder, Portable.archives(folder) {
            if !filesOnly {
                let missing = Portable.missing(folder) + (autoEngine ? StoryInputs.missing(in: folder) : [])
                if !missing.isEmpty {
                    steps.append("Choose my complete game folder. Missing game files include \(missing.joined(separator: ", ")).")
                }
            }
        } else {
            if folder != nil { steps.append("Reconnect the game drive.") }
            steps.append("Drop my GTA VI folder with .rpf files onto Setup or use Choose folder.")
        }
        if filesOnly {
            steps.append("Select Browse files. Stop when my archives appear.")
            return steps.joined(separator: "\n")
        }
        if game.map(Portable.executable) != true {
            steps.append("If Scarlett isn’t detected, choose my existing \(Portable.exeName).")
        }
        if autoEngine {
            if wantsOnline { steps.append("WinMac Online is experimental and shares the selected toolkit with Story. Server support varies.") }
            if !engine {
                steps.append("I can drop my game folder and Scarlett together. If Use WinMac is offered, let me confirm it. Otherwise let Ethanol download and verify WinMac 0.1.22 from GitHub. Use only the built-in installer. This requires macOS 15+, 16 GB of memory, Rosetta 2 and 4 GB of free space.")
                let version = toolkit3 ? "3.0 (experimental, separate saves)" : "4.0 beta 4"
                let source = image ? "Check the selected Game Porting Toolkit \(version) image." :
                    "If installation is needed, use Get from Apple for Game Porting Toolkit \(version). Save it to Downloads or use Choose DMG."
                steps.append("\(source) Let me review system prompts and choose Install WinMac if needed. Keep other installs intact.")
            }
        } else {
            if !engine {
                steps.append("Use only my trusted engine. Select Use existing if offered, or Choose engine to select a writable Engine folder or import from an older Ethanol.app. If unavailable, stop without downloading an engine.")
            }
            if !runtime {
                let source = image ? "Check the selected Game Porting Toolkit 3.0 image." :
                    "For Game Porting Toolkit 3.0, use Choose DMG or Get from Apple."
                steps.append("\(source) Allow 3 GB free. After I accept the Microsoft Windows SDK license, choose Install if needed.")
            }
        }
        if !wantsOnline {
            steps.append("Select Open launcher. Stop when Play is available.")
        } else if !autoEngine && runtime && !profile {
            steps.append("The Online profile is missing. Stop and report this without resetting Story.")
        } else {
            if !clients { steps.append("Choose Download for the Online clients and wait for verification.") }
            steps.append("Select Open Online. Stop at the server list with Auto selected.")
        }
        return steps.joined(separator: "\n")
    }

    static func current(image: URL? = nil, wantsOnline: Bool = false, filesOnly: Bool = false, autoEngine: Bool? = nil, toolkit3: Bool = MetalStory.toolkit3) -> String {
        guard Portable.enabled else { return local(engineFound: Places.isLayer(Places.layer)) }
        if filesOnly {
            return standalone(folder: Portable.directory, python: Portable.hasPython, filesOnly: true)
        }
        let selected = wantsOnline ? Portable.metalOnline : MetalStory.selected
        let managed = autoEngine ?? (MetalStory.supported && (selected || !Portable.hasEngine))
        return standalone(folder: Portable.directory, game: Portable.file, runtime: Portable.hasRuntime,
                          image: image.map(Portable.nonempty) == true, clients: wantsOnline && Portable.onlineFiles,
                          profile: wantsOnline && Portable.hasOnlineProfile, wantsOnline: wantsOnline,
                          python: Portable.hasPython, engine: managed ? selected && toolkit3 == MetalStory.toolkit3 && MetalStory.installed : Portable.hasEngine, autoEngine: managed, toolkit3: toolkit3)
    }

    static func copy(_ text: String, to board: NSPasteboard) -> Bool {
        board.clearContents()
        return board.setString(text, forType: .string)
    }
}

private final class PromptFeedback: ObservableObject {
    @Published var copied: Bool?
    private var reset: DispatchWorkItem?

    func copy(_ text: String) {
        reset?.cancel()
        copied = SetupPrompt.copy(text, to: .general)
        let task = DispatchWorkItem { [weak self] in self?.copied = nil }
        reset = task
        DispatchQueue.main.asyncAfter(deadline: .now() + 3, execute: task)
    }
}

struct CopyPromptButton: View {
    var inSetup = false
    var prompt: () -> String
    @StateObject private var feedback = PromptFeedback()
    @Environment(\.look) private var look

    var body: some View {
        let label = feedback.copied.map { $0 ? "Copied" : "Copy failed" } ?? "Copy AI prompt"
        Button { feedback.copy(prompt()) } label: {
            HStack(spacing: 7) {
                Image(systemName: feedback.copied == true ? "checkmark" : "doc.on.doc")
                    .font(.system(size: 12, weight: .medium))
                if inSetup {
                    Text(label).font(.system(size: 12, weight: .semibold, design: .monospaced))
                } else {
                    Caption(text: label, strength: 1)
                }
            }
            .foregroundStyle(look.ink)
            .frame(width: 142, height: 32)
            .background(look.ink.opacity(inSetup ? 0.1 : 0), in: Capsule())
            .contentShape(Rectangle())
        }
        .buttonStyle(Press())
        .accessibilityLabel(label)
        .help("Copy setup instructions to paste into an AI assistant. Your paths and account details stay private.")
    }
}
