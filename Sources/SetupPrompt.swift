import AppKit
import SwiftUI

/// The clipboard is a handoff to an assistant the player chooses. Describe
/// checks with fixed phrases and known archive names, never paths or logs.
enum SetupPrompt {
    private static let opening = """
    Help me finish setting up Ethanol for GTA VI on my Apple silicon Mac. If you have Mac access, do the work in Ethanol and verify the result. Otherwise guide me one step at a time. Check the current screen first and skip anything already complete.
    """
    private static let limits = """
    Use only my existing game files. Keep them on my drive. Preserve my apps, saves, settings, mods and caches. Leave sign-in, license agreements and system approvals to me, then continue when I’m done. Stop before launching the game or joining a server. Tell me what you verified and any exact step still blocked.
    """

    static func local(engineFound: Bool) -> String {
        let engine = engineFound ? "Ethanol detected its engine folder." :
            "The engine folder is missing. Help me locate my existing Ethanol engine. Choose Folder expects the engine folder and immediately launches the game, so leave that selection to me."
        return """
        \(opening)

        This is the local edition with Logs in the toolbar. \(engine) Check the launcher and open Game Files to verify the archive list, then return to the launcher. If I need to connect a new game folder, help me open the standalone Mac edition with File → Setup. Keep both editions.

        \(limits)
        """
    }

    static func standalone(folder: URL?, game: URL?, runtime: Bool, image: Bool,
                           clients: Bool, profile: Bool, wantsOnline: Bool, python: Bool = true, engine: Bool = true) -> String {
        let missing = folder.map(Portable.missing) ?? Portable.required
        let validExe = game.map(Portable.executable) == true
        var steps = [opening, "Open Ethanol → File → Setup (⌘,)."]
        if !python {
            steps.append("Help me install Python 3.12, 3.13 or 3.14 from python.org in its standard location. Reopen Ethanol.")
        }
        if folder == nil {
            steps.append("Choose my extracted GTA VI folder containing the .rpf files, or its parent if the archives are in App. If unsure which folder is mine, ask me to point it out.")
        } else if !missing.isEmpty {
            steps.append("The linked folder is missing readable archives (\(missing.joined(separator: ", "))). Help me reconnect the drive or choose my complete game folder. Browsing alone doesn’t confirm play readiness.")
        }
        if !validExe {
            steps.append("Check Scarlett executable after the folder is linked. If it wasn’t detected, choose my existing \(Portable.exeName).")
        }
        if !engine {
            steps.append("Help me choose my existing trusted, writable Ethanol Engine folder. If I don’t have it, skip runtime and Online installation, verify Browse files and explain that play needs a separate engine. Do not fetch an engine for me.")
        }
        if !runtime {
            let source = image ? "Confirm the selected disk image is Apple’s Game Porting Toolkit 3.0." :
                "Use Choose DMG if I already have Apple’s Game Porting Toolkit 3.0. Otherwise use Get from Apple and save version 3.0 to Downloads."
            steps.append("Allow 3 GB free for the Mac runtime. \(source) Let me review the Microsoft Windows SDK license and Apple prompts. Use Install once approved and wait for Installed. Keep the disk images mounted while setup runs.")
        }
        if wantsOnline {
            if !clients {
                steps.append("I also want Online. Use Download in the Online row to install VI:MP Stable and Beta. Wait for verification.")
            }
            if runtime && !profile {
                steps.append("The separate Online profile is missing. If Online returns to Setup, report that problem without resetting the working Story runtime.")
            }
            steps.append("Verify that Online opens the server list with Auto selected. Leave single-player mods off for Online.")
        } else {
            steps.append("Online is optional. Skip it unless I ask for it.")
        }
        steps.append("Confirm Setup says Ready to play or offers Go to launcher. Verify Game Files lists my archives and return to the launcher.")
        steps.insert(limits, at: 1)
        return steps.joined(separator: "\n\n")
    }

    static func current(image: URL? = nil, wantsOnline: Bool = false) -> String {
        guard Portable.enabled else { return local(engineFound: Places.isLayer(Places.layer)) }
        return standalone(folder: Portable.directory, game: Portable.file, runtime: Portable.hasRuntime,
                          image: image.map(Portable.nonempty) == true, clients: Portable.onlineFiles,
                          profile: Portable.hasOnlineProfile, wantsOnline: wantsOnline,
                          python: Portable.hasPython, engine: Portable.hasEngine)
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
