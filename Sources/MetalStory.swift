import Foundation

/// Story and Online adapter for WinMac v0.1.22 by sahib453 and contributors.
/// The caller merges these settings into ClientPrivacy.childEnvironment().
enum MetalStory {
    static func arguments(root: URL, executable: URL) -> [String] {
        // Pass both paths as individual arguments to /bin/bash. Never interpret a selected path as shell text.
        [root.appendingPathComponent("tools/macos/repro-native.sh").path, executable.path]
    }

    static func environment(root: URL, folder: URL, executable: URL, options: [String], showFPS: Bool) -> [String: String] {
        let safe = options.contains("--safe-profile")
        func value(_ key: String) -> String? {
            guard !safe, let index = options.firstIndex(of: key), options.indices.contains(index + 1) else { return nil }
            return options[index + 1]
        }

        // 900p has no exact match in the engine's 16:9 modes. Series S supports up to 1080p.
        let output: String
        switch value("--res") {
        case "1600x900": output = "1664x936"
        case "1920x1080": output = "1920x1080"
        case "2560x1440": output = "2560x1440"
        default: output = "1280x720"
        }
        let mode: String
        switch value("--scale") {
        case "0.58": mode = "balanced"
        case "0.50": mode = "50%"
        default: mode = "quality"  // 67%
        }

        // Managed Story offers only the MetalFX bridge included in the prebuilt release.
        let scaled = safe || !options.contains("--no-fsr")
        var generate = false
        if #available(macOS 26, *) {
            generate = scaled && !safe && options.contains("--fg") && !options.contains("--no-fg")
        }
        var env = [
            "WINEPREFIX": profile(root: root, online: false).path,
            "WINMAC_SAVES_FOLDER": "0", // Saves, controls and settings stay inside this Wine prefix.
            "WINMAC_HOST_PADS": "1",
            "WINMAC_GAME_DIR": "Z:" + folder.path.replacingOccurrences(of: "/", with: "\\"),
            "WINMAC_GPU": "metal",
            "WINMAC_CONSOLE": output == "2560x1440" ? "series-x" : "series-s",
            "WINMAC_OUTPUT": output,
            "WINMAC_UPSCALER": scaled ? "metalfx" : "own",
            "WINMAC_UPSCALER_MODE": scaled ? mode : "quality",
            "WINMAC_FIDELITYFX_METALFX": scaled ? "temporal" : "0",
            "WINMAC_METALFX_FG": generate ? "1" : "0",
            "WINMAC_METAL_FPS_OVERLAY": showFPS ? "1" : "0",
            "WINMAC_FRAME_RATE": "30",
            "WINMAC_APP": "1",
            "WINMAC_APP_NAME": "Ethanol",
            "WINMAC_MODS": "0",
            "WINMAC_KEYS": "", // Leave all prompts to the player.
            // Override play-main-mac.sh's reduced street population and draw distance.
            "WINMAC_CROWD_DENSITY": "1",
            "WINMAC_TRAFFIC_DENSITY": "1",
            "WINMAC_DRAW_SCALE": "1"
        ]
        env["WINMAC_APP_ICON"] = Bundle.main.path(forResource: "AppIcon", ofType: "icns")
        // The separate prewarmer always looks for shaders.rpf beside the executable.
        // With split inputs let the running engine use WINMAC_GAME_DIR instead.
        if executable.deletingLastPathComponent().standardizedFileURL.path != folder.standardizedFileURL.path {
            env["WINMAC_PREWARM"] = "0"
        }
        return env
    }
}

extension MetalStory {
    static var toolkit3: Bool { UserDefaults.standard.bool(forKey: "storyGPTK3") }
    static func location(toolkit3: Bool) -> URL {
        Portable.root.appendingPathComponent(toolkit3 ? "WinMac-0.1.22-GPTK3" : "WinMac-0.1.22")
    }
    static var root: URL { location(toolkit3: toolkit3) }
    static let supported = ProcessInfo.processInfo.operatingSystemVersion.majorVersion >= 15 &&
        ProcessInfo.processInfo.physicalMemory >= 16 * 1024 * 1024 * 1024
    static let required = [
        "tools/macos/repro-native.sh", "tools/macos/play-main-mac.sh", "tools/macos/winmac.sh",
        "target/engine/engine.json", "target/engine/x86_64-pc-windows-gnullvm/release/winmac.exe",
        "target/engine/release/winmac", "target/wine-cx/bin/wine", "target/wine-cx/bin/wineserver",
        "target/metal/x86_64-unix/winmac_metal.so",
        "target/metal/x86_64-windows/winmac_metal.dll", "target/metal/arm64-unix/winmac_metal.dylib",
        "target/wine-cx/lib/external/D3DMetal.framework/Versions/A/Resources/libmetalirconverter.dylib"
    ]
    static func complete(at location: URL) -> Bool {
        guard location.standardizedFileURL.path == location.resolvingSymlinksInPath().path else { return false }
        return required.allSatisfy {
            let item = location.appendingPathComponent($0)
            return Portable.nonempty(item) && (!($0.hasSuffix(".sh") || $0.contains("/bin/")) ||
                FileManager.default.isExecutableFile(atPath: item.path))
        }
    }
    static var selected: Bool {
        Portable.enabled && UserDefaults.standard.bool(forKey: "winMacStory")
    }
    static func profile(root: URL, online: Bool) -> URL {
        online ? Portable.mp.appendingPathComponent(root.lastPathComponent + "/prefix")
               : root.appendingPathComponent("target/wineprefix-play")
    }
    static var installed: Bool { supported && complete(at: root) }
    static let images = ["Game_Porting_Toolkit_4.0_beta_4.dmg", "Game Porting Toolkit 4.0 beta 4.dmg",
                         "Evaluation environment for Windows games 4.0 beta 4.dmg"]
}

/// WinMac looks up title libraries and package metadata beside the EXE.
/// For split inputs give this run a private view without writing to either source.
final class StoryInputs {
    static let libraries = ["XboxBvhBuilder.dll", "libHttpClient.GDK.dll", "Bink2Scarlett.dll"]
    static func missing(in folder: URL) -> [String] {
        libraries.filter { !Portable.nonempty(folder.appendingPathComponent($0)) }
    }

    let executable: URL
    private var directory: URL?
    private var links: [URL] = []

    init(folder: URL, file: URL, parent: URL) throws {
        if folder.standardizedFileURL.path == file.deletingLastPathComponent().standardizedFileURL.path {
            executable = file
            return
        }
        let fm = FileManager.default
        let staging = parent.appendingPathComponent("StoryInputs-" + UUID().uuidString)
        executable = staging.appendingPathComponent(Portable.exeName)
        try fm.createDirectory(at: staging, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        directory = staging
        do {
            var items = try fm.contentsOfDirectory(at: folder.resolvingSymlinksInPath(), includingPropertiesForKeys: nil, options: [.skipsHiddenFiles])
            items = items.filter {
                ["dll", "xml", "config", "bin", "rpf", "pri", "alignmentchunk", "xvd"].contains($0.pathExtension.lowercased()) ||
                ["data", "pack"].contains($0.lastPathComponent.lowercased())
            }
            for item in items + [file] {
                let link = item == file ? executable : staging.appendingPathComponent(item.lastPathComponent)
                try fm.createSymbolicLink(at: link, withDestinationURL: item)
                links.append(link)
            }
        } catch { clear(); throw error }
    }

    // Only unlink the symlinks we created. Never recursively remove a user folder.
    private func clear() {
        for item in links where (try? FileManager.default.destinationOfSymbolicLink(atPath: item.path)) != nil {
            _ = unlink(item.path)
        }
        if let directory { _ = rmdir(directory.path) }
        links.removeAll()
        directory = nil
    }
    deinit { clear() }
}
