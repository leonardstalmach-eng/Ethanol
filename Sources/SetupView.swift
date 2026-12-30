import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct SetupView: View {
    @ObservedObject var model: SetupController
    @Environment(\.look) private var look
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var done: Bool { model.state.done(model.step, model.mode) }
    private var finishLabel: String {
        switch model.mode {
        case .story: return "Open launcher"
        case .online: return "Open Online"
        case .files: return "Browse files"
        }
    }
    private var title: String {
        if model.active && model.metalStep { return model.fetchingMetal ? "Downloading WinMac" : "Installing WinMac" }
        if model.active { return model.step == .engine ? "Importing engine" : "Setting up \(model.step.rawValue.lowercased())" }
        switch model.step {
        case .python: return "Install Python"
        case .folder:
            if model.state.folder && !done { return "Some game files are missing" }
            return done ? "Game folder connected" : "Connect your game folder"
        case .exe: return done ? "Scarlett found" : "Locate the executable"
        case .engine where model.metalStep:
            if done { return "WinMac ready" }
            if model.candidateInstalled { return "WinMac is installed" }
            return model.metalImage == nil ? "Get Apple’s toolkit" : "Install WinMac"
        case .engine: return done ? "Engine connected" : model.suggestion != nil ? "Use your existing engine" : "Connect an engine"
        case .runtime:
            if model.state.runtime { return done ? "Runtime installed" : "Online profile missing" }
            if model.dmg != nil { return "Install the Mac runtime" }
            return "Get the Mac runtime"
        case .clients: return done ? "Online installed" : "Add Online"
        case .finish:
            switch model.mode {
            case .story: return "Ready for Story"
            case .online: return model.state.metal ? "Online setup complete" : "Ready for Online"
            case .files: return "Ready to browse"
            }
        }
    }
    // A setup helper can include an absolute path in a diagnostic. Keep it
    // out of the visible status, selection and tooltip.
    private var statusText: String {
        let text = model.message
        guard text.contains("/") || text.contains("\\") else { return text }
        return model.active ? "Setup is working…" : "Setup stopped. Check the selected file and folder permissions, then try again."
    }
    private var subtitle: String {
        if model.active { return statusText }
        switch model.step {
        case .python: return "This source build needs Python 3.12–3.14. Reopen Ethanol after installing."
        case .folder:
            if !done && model.state.folder { return "Missing " + model.missing.joined(separator: ", ") + ". You can still browse files." }
            if done { return model.folder?.lastPathComponent ?? "" }
            if model.mode == .files { return "Drop the folder containing your .rpf files here. No engine needed." }
            let hint = "Drop your GTA VI folder here, with Scarlett alongside it or inside."
            return model.mode == .online && model.state.managed ? hint + " WinMac Online is experimental." : hint
        case .exe: return done ? model.game?.lastPathComponent ?? "" : "Drop game_scarlett_master.exe here or select it in Finder."
        case .engine where model.metalStep:
            if done || model.candidateInstalled {
                let info = "WinMac 0.1.22  ·  GPTK " + model.toolkitVersion
                if model.mode == .online { return info + "  ·  Experimental Online. Story shares this toolkit." }
                return info + (model.toolkit3 ? "  ·  Experimental" : "")
            }
            if model.toolkit3 {
                return (model.metalImage == nil ? "Save Apple’s 3.0 DMG to Downloads. " : "Apple’s 3.0 image selected. ") +
                    "Experimental. WinMac recommends 4.0. Uses separate saves and 4 GB of free space."
            }
            if model.metalImage == nil {
                return "Save Game Porting Toolkit 4.0 beta 4 to Downloads. Ethanol will find it automatically. WinMac needs Rosetta 2 and 4 GB free."
            }
            return (model.prepared ? "WinMac 0.1.22 verified." : "WinMac 0.1.22 from GitHub · 62 MB.") + " Install with Apple’s Game Porting Toolkit 4.0 beta 4. Allow 4 GB and review system prompts."
        case .engine:
            if done { return model.engine?.lastPathComponent ?? "" }
            if let suggestion = model.suggestion { return "Found \(suggestion.lastPathComponent) in your Ethanol library. Review it before connecting." }
            return "Choose a trusted Ethanol Engine or earlier portable app. Automatic setup needs macOS 15+ and 16 GB of memory."
        case .runtime:
            if model.state.runtime {
                return done ? "Wine 11 and D3DMetal 3.0 are installed on this Mac." :
                    "The Online profile is missing. Restore your Online profile from a backup. Your Story profile is unchanged."
            }
            if let image = model.dmg { return image.lastPathComponent + "  ·  Allow 3 GB" }
            return "Save Apple’s Game Porting Toolkit 3.0 to Downloads, or drop its disk image here. Allow 3 GB for setup."
        case .clients:
            let clients = "VI:MP Stable and Beta with the Mac menu helper. About 32 MB from VI:MP."
            return clients + (model.state.managed ? " WinMac Online is experimental. Story mods stay off." : " Story mods stay off in Online.")
        case .finish:
            switch model.mode {
            case .story where model.state.metal: return "WinMac 0.1.22  ·  The first launch prepares shaders. Press Play to start, then F10 for in-game settings."
            case .story: return "Choose your settings in the launcher. The game starts when you press Play."
            case .online where model.state.metal: return "WinMac Online is experimental. Server support varies. You’ll confirm your name and server before joining."
            case .online: return "Pick a community server. You’ll confirm your name before joining."
            case .files: return "Browse \(model.folder?.lastPathComponent ?? "your folder") in read-only mode. Press ⌘1 to return."
            }
        }
    }
    private var symbol: String {
        if model.dragging { return "arrow.down.circle.fill" }
        if done { return "checkmark.circle.fill" }
        switch model.step {
        case .folder: return "folder.fill"
        case .exe: return "doc.badge.gearshape"
        case .engine: return "cpu.fill"
        case .runtime: return "externaldrive.fill"
        case .clients: return "globe"
        case .python: return "arrow.down.circle.fill"
        case .finish: return "checkmark.circle.fill"
        }
    }
    var body: some View {
        VStack(spacing: 0) {
            HStack {
                DotText(text: "ETHANOL", pitch: 4.3)
                Spacer()
                CopyPromptButton(inSetup: true) {
                    SetupPrompt.current(image: model.state.managed ? model.metalImage : model.dmg,
                                        wantsOnline: model.mode == .online, filesOnly: model.mode == .files,
                                        autoEngine: model.state.managed, toolkit3: model.toolkit3)
                }
            }
            .padding(.top, 40)
            modes.padding(.top, 22)
            progress.padding(.vertical, 18)
            VStack(spacing: 0) {
                ZStack {
                    Canvas { context, size in
                        for i in -10...10 {
                            for j in -2...2 {
                                let d = hypot(Double(i), Double(j))
                                guard d > 2.5 else { continue }
                                let point = CGRect(x: size.width/2 + CGFloat(i)*13-1.6,
                                                   y: size.height/2 + CGFloat(j)*13-1.6, width: 3.2, height: 3.2)
                                context.fill(Path(ellipseIn: point), with: .color(look.ink.opacity(max(0.06, 0.34 - d*0.028))))
                            }
                        }
                    }.accessibilityHidden(true)
                    if model.active { ProgressView().controlSize(.large) }
                    else { Image(systemName: symbol).font(.system(size: 41, weight: .medium)).accessibilityHidden(true) }
                }.frame(height: 60)
                Text(title).font(.system(size: 26, weight: .semibold)).tracking(-0.45)
                    .padding(.top, 13).multilineTextAlignment(.center).accessibilityAddTraits(.isHeader)
                Text(verbatim: subtitle).font(.system(size: 14)).foregroundStyle(look.ink.opacity(0.76))
                    .multilineTextAlignment(.center).lineLimit(3).truncationMode(.middle).help(subtitle)
                    .frame(maxWidth: 470, minHeight: 39).padding(.top, 5)
                controls.padding(.top, 17)
            }
            .padding(.horizontal, 22).frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(look.ink.opacity(model.dragging ? 0.16 : 0.065), in: RoundedRectangle(cornerRadius: 24))
            .overlay(RoundedRectangle(cornerRadius: 24).stroke(look.ink.opacity(model.dragging ? 0.88 : 0.14),
                         style: StrokeStyle(lineWidth: model.dragging ? 2 : 1, dash: done || model.active ? [] : [5, 5])))
            .contentShape(Rectangle())
            .onDrop(of: [UTType.fileURL.identifier], isTargeted: $model.dragging, perform: model.dropped)
            footer.frame(height: 72)
        }
        .padding(.horizontal, 30)
        .disabled(model.active)
        .foregroundStyle(look.ink).background(look.paper).tint(look.ink)
        .animation(reduceMotion ? nil : .easeInOut(duration: 0.16), value: model.step)
        .ignoresSafeArea()
    }

    private var modes: some View {
        HStack(spacing: 0) {
            ForEach(SetupMode.allCases, id: \.self) { mode in
                let selected = mode == model.mode
                Button { model.setMode(mode) } label: {
                    Label(mode.rawValue, systemImage: mode.symbol)
                        .font(.system(size: 13, weight: .semibold))
                        .frame(maxWidth: .infinity).frame(height: 34)
                        .foregroundStyle(selected ? look.paper : look.ink.opacity(0.82))
                        .background(selected ? look.ink : Color.clear, in: Capsule())
                        .contentShape(Capsule())
                }.buttonStyle(Press()).accessibilityAddTraits(selected ? .isSelected : [])
            }
        }
        .padding(4).background(look.ink.opacity(0.09), in: Capsule())
    }

    private var progress: some View {
        HStack(spacing: 10) {
            let steps = model.state.steps(model.mode)
            ForEach(steps, id: \.self) { item in
                let complete = model.state.done(item, model.mode)
                let current = item == model.step
                Button { model.selectStep(item) } label: {
                    VStack(spacing: 8) {
                        Capsule().frame(height: 3).opacity(current || complete ? 1 : 0.23)
                        HStack(spacing: 4) {
                            if complete { Image(systemName: "checkmark").fontWeight(.bold) }
                            Text(item.rawValue).lineLimit(1).minimumScaleFactor(0.85)
                        }.font(.system(size: 11, weight: .semibold, design: .monospaced))
                            .opacity(current || complete ? 1 : 0.62)
                    }.frame(maxWidth: .infinity).contentShape(Rectangle())
                }.buttonStyle(.plain)
                 .accessibilityLabel(item.rawValue + (complete ? ", complete" : ""))
                 .accessibilityAddTraits(current ? .isSelected : [])
                 .disabled(!model.state.python && item != .python)
            }
        }
    }

    @ViewBuilder private var controls: some View {
        if model.active {
            Text("Keep Ethanol open").font(.system(size: 12, design: .monospaced))
        } else if model.step == .finish {
            action(finishLabel) { model.finish(model.mode) }
        } else if done {
            HStack(spacing: 12) {
                if model.step == .clients { action("Verify", primary: false) { model.installOnline() } }
                else if model.step != .runtime {
                    action("Change", primary: false) { model.choose(model.step) }
                    if model.metalStep && model.state.metal {
                        action(model.toolkit3 ? "Try GPTK 4" : "Try GPTK 3", primary: false) { model.switchToolkit() }
                    }
                    if model.step == .engine && !model.state.metal && MetalStory.supported {
                        action("Use WinMac", primary: false) { model.offerMetal() }
                    }
                }
                action("Continue") { model.advance() }
            }
        } else {
            switch model.step {
            case .folder, .exe:
                VStack(spacing: 10) {
                    if model.autoOffer && !model.candidateInstalled && !model.prepared {
                        Toggle("Download WinMac from GitHub automatically (62 MB)", isOn: $model.autoDownload)
                            .toggleStyle(.checkbox).font(.system(size: 12))
                    }
                    if model.step == .folder { action("Choose folder") { model.choose(.folder) } }
                    else { action("Choose Scarlett") { model.choose(.exe) } }
                }
            case .engine where model.metalStep:
                VStack(spacing: 11) {
                    HStack(spacing: 10) {
                        if model.candidateInstalled {
                            action("Use WinMac") { model.useMetal() }
                        } else {
                            action("Choose DMG", primary: false) { model.choose(.runtime) }
                            if model.metalImage != nil { action("Install WinMac") { model.installWinMac() } }
                            else { action("Get from Apple") { model.getApple() } }
                        }
                    }
                    HStack(spacing: 18) {
                        if let suggested = model.suggestion {
                            Button("Use existing") { model.attach(suggested, as: .engine) }
                        }
                        Button("Choose engine") { model.choose(.engine) }
                        Button(model.toolkit3 ? "Use GPTK 4" : "Try GPTK 3") { model.switchToolkit() }
                        if !model.prepared && !model.candidateInstalled {
                            Button("Download WinMac") { model.downloadWinMac() }
                        }
                    }.buttonStyle(.plain).font(.system(size: 12, weight: .medium))
                }
            case .engine:
                HStack(spacing: 12) {
                    if let suggested = model.suggestion {
                        action("Choose engine", primary: false) { model.choose(.engine) }
                        action("Use existing") { model.attach(suggested, as: .engine) }
                    } else { action("Choose engine") { model.choose(.engine) } }
                }
            case .python:
                action("Get Python") { NSWorkspace.shared.open(URL(string: "https://www.python.org/downloads/macos/")!) }
            case .runtime:
                if model.state.runtime {
                    action("Check again") { model.advance() }
                } else {
                    VStack(spacing: 13) {
                        if model.dmg != nil {
                            HStack(spacing: 5) {
                                Toggle("I agree to the", isOn: $model.agreed).toggleStyle(.checkbox)
                                Link("Microsoft Windows SDK license", destination: URL(string: "https://aka.ms/WinSDKLicenseURL")!).underline()
                            }.font(.system(size: 13))
                        }
                        HStack(spacing: 12) {
                            action("Choose DMG", primary: false) { model.choose(.runtime) }
                            if model.dmg != nil {
                                action("Install", disabled: !model.agreed) { model.install() }
                            } else { action("Get from Apple") { model.getApple() } }
                        }
                    }
                }
            case .clients: action("Download") { model.installOnline() }
            case .finish: EmptyView()
            }
        }
    }

    private func action(_ label: String, primary: Bool = true, disabled: Bool = false,
                        _ onTap: @escaping () -> Void) -> some View {
        Button(action: onTap) {
            Text(label).font(.system(size: 14, weight: .semibold)).fixedSize()
                .padding(.horizontal, 24).frame(height: 39)
                .foregroundStyle(primary ? look.paper : look.ink)
                .background(primary ? look.ink : look.ink.opacity(0.11), in: Capsule())
        }
        .buttonStyle(Press()).disabled(disabled).opacity(disabled ? 0.42 : 1)
        .keyboardShortcut(primary ? .defaultAction : nil)
    }

    private var footer: some View {
        HStack(spacing: 12) {
            if model.waiting { ProgressView().controlSize(.small) }
            if !model.message.isEmpty && !model.active {
                Text(verbatim: statusText).font(.system(size: 12)).lineLimit(3)
                    .help(statusText).textSelection(.enabled)
            } else if model.state.folder && model.state.python && model.mode != .files {
                Button("Browse files") { model.finish(.files) }.buttonStyle(.plain)
                    .font(.system(size: 13, weight: .medium))
            } else {
                Label(model.mode == .files ? "Read-only access" : "Your game files stay on this Mac", systemImage: "lock")
                    .font(.system(size: 12)).opacity(0.7)
            }
            Spacer(minLength: 0)
            Button("Finish later") { model.finish() }.buttonStyle(.plain)
                .font(.system(size: 13, weight: .medium)).fixedSize().keyboardShortcut(.cancelAction)
        }
    }
}
