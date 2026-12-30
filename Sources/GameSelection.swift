import Foundation

/// Validate the entire selection before changing either saved path.
struct GameSelection {
    let folder: URL
    let executable: URL?

    init?(pair urls: [URL]) {
        guard urls.count == 2, urls.allSatisfy({ $0.isFileURL }),
              let file = urls.first(where: Portable.executable),
              let directory = urls.first(where: { $0 != file }),
              let resolved = Portable.resolve(directory) else { return nil }
        folder = resolved
        executable = file
    }

    init?(folder url: URL, previousFolder: URL?, previousFile: URL?) {
        guard let resolved = Portable.resolve(url) else { return nil }
        folder = resolved
        // Respect an explicit choice, including Scarlett dropped before the folder.
        // Changing installations must never silently carry the old executable over.
        if previousFolder == nil || previousFolder?.standardizedFileURL.path == resolved.standardizedFileURL.path,
           let previousFile, Portable.executable(previousFile) {
            executable = previousFile
        } else {
            let adjacent = resolved.appendingPathComponent(Portable.exeName)
            executable = Portable.executable(adjacent) ? adjacent : nil
        }
    }

    func save(to preferences: UserDefaults) {
        preferences.set(folder.path, forKey: "gameFolder")
        preferences.set(executable?.path, forKey: "gameFile")
    }
}
