import Darwin
import Foundation

/// Discovery never chooses an engine for the user. Import only after confirming
/// the source with the user. Bundle metadata identifies a layout, not a signer.
enum EngineImport {
    private static let fm = FileManager.default
    private static let readFlags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW_ANY | O_NONBLOCK

    // Darwin's standard temporary directories use these two system aliases.
    // Avoid resolving any user-controlled links, including parent components.
    private static func localPath(_ url: URL) -> String? {
        guard url.isFileURL, (url.host ?? "").isEmpty, !url.pathComponents.contains("..") else { return nil }
        let path = url.path
        if path.hasPrefix("/var/") || path.hasPrefix("/tmp/") { return "/private" + path }
        return path
    }

    private static func readable(_ url: URL, directory: Bool = false) -> Bool {
        guard let path = localPath(url) else { return false }
        let file = open(path, readFlags | (directory ? O_DIRECTORY : 0))
        guard file >= 0 else { return false }
        defer { close(file) }
        var info = stat()
        return fstat(file, &info) == 0 && (info.st_mode & S_IFMT) == (directory ? S_IFDIR : S_IFREG)
    }

    private static func valid(_ folder: URL, writable: Bool) -> Bool {
        guard readable(folder, directory: true),
              Portable.engineFiles.allSatisfy({ readable(folder.appendingPathComponent($0)) }),
              readable(folder.appendingPathComponent("ethanol/runtime/shader-replace"), directory: true)
        else { return false }
        return Portable.engineProblem(folder, requireWritable: writable) == nil
    }

    static func resolve(_ candidate: URL) -> URL? {
        // Never attach an engine in place inside a signed application bundle.
        guard !candidate.pathComponents.contains(where: { $0.lowercased().hasSuffix(".app") }) else { return nil }
        return [candidate, candidate.appendingPathComponent("Engine")].first { valid($0, writable: true) }
    }

    /// Check only immediate versioned children of the supplied library. A
    /// previous import has the same numeric build followed by its unique ID.
    static func suggested(in root: URL) -> URL? {
        guard readable(root, directory: true),
              let entries = try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: [.creationDateKey])
        else { return nil }
        let candidates = entries.compactMap { url -> (url: URL, build: String)? in
            let name = url.lastPathComponent
            if name == "Engine" { return (url, "") }
            guard name.hasPrefix("Engine-") else { return nil }
            let parts = name.dropFirst(7).split(separator: "-", maxSplits: 1, omittingEmptySubsequences: false)
            guard let first = parts.first, isVersion(String(first)),
                  parts.count == 1 || UUID(uuidString: String(parts[1])) != nil else { return nil }
            return (url, String(first))
        }
        let newest = candidates.sorted { lhs, rhs in
            let order = lhs.build.compare(rhs.build, options: .numeric)
            if order != .orderedSame { return order == .orderedDescending }
            let left = try? lhs.url.resourceValues(forKeys: [.creationDateKey]).creationDate
            let right = try? rhs.url.resourceValues(forKeys: [.creationDateKey]).creationDate
            return (left ?? .distantPast) > (right ?? .distantPast)
        }
        return newest.first { valid($0.url, writable: true) }?.url
    }

    private static func isVersion(_ string: String) -> Bool {
        string.count <= 40 && string.range(of: #"^[0-9]+(?:\.[0-9]+)*$"#, options: .regularExpression) != nil
    }

    private static func legacyBundle(_ app: URL) -> (engine: URL, version: String)? {
        let contents = app.appendingPathComponent("Contents")
        let info = contents.appendingPathComponent("Info.plist")
        let executable = contents.appendingPathComponent("MacOS/Ethanol")
        let engine = contents.appendingPathComponent("Resources/Engine")
        guard app.pathExtension.lowercased() == "app", readable(info),
              let size = try? info.resourceValues(forKeys: [.fileSizeKey]).fileSize, size <= 1_048_576,
              let data = try? Data(contentsOf: info),
              let plist = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any],
              plist["CFBundleIdentifier"] as? String == "com.leonard.ethanol.portable",
              plist["CFBundleName"] as? String == "Ethanol",
              plist["CFBundleExecutable"] as? String == "Ethanol",
              let version = plist["CFBundleVersion"] as? String, isVersion(version),
              readable(executable), Portable.nonempty(executable), fm.isExecutableFile(atPath: executable.path),
              valid(engine, writable: false) else { return nil }
        return (engine, version)
    }

    static func embedded(in app: URL) -> URL? { legacyBundle(app)?.engine }

    private struct Failure: LocalizedError {
        let errorDescription: String?
        init(_ text: String) { errorDescription = text }
    }

    /// Recheck the app after confirmation, then publish only a complete copy.
    /// No engine scripts or app executables run during this operation.
    static func importCopy(from embedded: URL, into root: URL) throws -> URL {
        let app = embedded.deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        guard let bundle = legacyBundle(app), bundle.engine.path == embedded.path,
              let from = localPath(embedded), let to = localPath(root),
              !root.pathComponents.contains(where: { $0.lowercased().hasSuffix(".app") })
        else { throw Failure("Choose an older Ethanol app with a complete embedded engine.") }

        let source = open(from, readFlags | O_DIRECTORY)
        guard source >= 0 else { throw posixError() }
        defer { close(source) }
        let destination = try createRoot(to)
        defer { close(destination) }
        let id = UUID().uuidString
        let staging = ".engine-import-" + id
        let name = "Engine-" + bundle.version + "-" + id
        guard mkdirat(destination, staging, 0o700) == 0 else { throw posixError() }
        let temp = root.appendingPathComponent(staging)
        do {
            let folder = openat(destination, staging, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
            guard folder >= 0 else { throw posixError() }
            defer { close(folder) }
            try copyTree(source, folder)
            guard valid(temp, writable: true) else { throw Failure("The copied engine is incomplete.") }
            guard renameatx_np(destination, staging, destination, name, UInt32(RENAME_EXCL)) == 0
            else { throw posixError() }
        } catch {
            // Only our unpublished, uniquely named staging directory is removed.
            try? fm.removeItem(at: temp)
            throw error
        }
        return root.appendingPathComponent(name, isDirectory: true)
    }

    private static func posixError() -> POSIXError { POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }

    /// Do not create a directory through a symlink already present in the path.
    private static func createRoot(_ path: String) throws -> Int32 {
        var current = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)
        guard current >= 0 else { throw posixError() }
        for component in path.split(separator: "/").map(String.init) {
            var next = openat(current, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
            if next < 0 && errno == ENOENT && mkdirat(current, component, 0o700) == 0 {
                next = openat(current, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
            }
            if next < 0 {
                let error = posixError()
                close(current)
                throw error
            }
            close(current)
            current = next
        }
        return current
    }

    /// Traverse by directory handle. Reject links and special files, and create
    /// every destination exclusively with write access for the current user.
    private static func copyTree(_ source: Int32, _ target: Int32) throws {
        let fd = dup(source)
        guard fd >= 0 else { throw posixError() }
        guard let directory = fdopendir(fd) else {
            let error = posixError()
            close(fd)
            throw error
        }
        defer { closedir(directory) }
        while true {
            errno = 0
            guard let entry = readdir(directory) else {
                if errno != 0 { throw posixError() }
                return
            }
            let count = Int(entry.pointee.d_namlen)
            let raw = withUnsafeBytes(of: &entry.pointee.d_name) { String(bytes: $0.prefix(count), encoding: .utf8) }
            guard let name = raw else { throw Failure("Unsupported filename in the engine folder.") }
            if name == "." || name == ".." { continue }
            var info = stat()
            guard fstatat(source, name, &info, AT_SYMLINK_NOFOLLOW) == 0 else { throw posixError() }
            let kind = info.st_mode & S_IFMT
            guard kind == S_IFREG || kind == S_IFDIR else {
                throw Failure("The engine contains a link or special file. Choose an unmodified Ethanol app.")
            }
            let input = openat(source, name, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW)
            guard input >= 0 else { throw posixError() }
            defer { close(input) }
            if kind == S_IFDIR {
                guard mkdirat(target, name, 0o700) == 0 else { throw posixError() }
                let folder = openat(target, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)
                guard folder >= 0 else { throw posixError() }
                defer { close(folder) }
                try copyTree(input, folder)
            } else {
                let mode: mode_t = info.st_mode & 0o111 == 0 ? 0o600 : 0o700
                let output = openat(target, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode)
                guard output >= 0 else { throw posixError() }
                defer { close(output) }
                guard fcopyfile(input, output, nil, copyfile_flags_t(COPYFILE_DATA | COPYFILE_XATTR)) == 0
                else { throw posixError() }
            }
        }
    }
}
