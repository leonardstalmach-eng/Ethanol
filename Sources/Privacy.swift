import Foundation
import Darwin

/// A launch from a terminal or another app may inherit development credentials.
enum ClientPrivacy {
    static func childEnvironment(_ parent: [String: String] = ProcessInfo.processInfo.environment) -> [String: String] {
        let keep = ["HOME", "USER", "LOGNAME", "TMPDIR", "LANG", "LC_ALL", "LC_CTYPE", "__CF_USER_TEXT_ENCODING"]
        var result = parent.filter { keep.contains($0.key) }
        result["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin"
        return result
    }

    /// Reject redirected logs before truncation, even on an upgrade from a previous build.
    static func openLog(_ url: URL) -> FileHandle? {
        let fd = open(url.path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_CREAT, 0o600)
        guard fd >= 0 else { return nil }
        var info = stat()
        guard fstat(fd, &info) == 0, info.st_uid == geteuid(), info.st_nlink == 1,
              info.st_mode & S_IFMT == S_IFREG, fchmod(fd, 0o600) == 0, ftruncate(fd, 0) == 0 else {
            close(fd)
            return nil
        }
        return FileHandle(fileDescriptor: fd, closeOnDealloc: true)
    }

    static func launchError(_ text: String, code: Int32, multiplayer: Bool) -> String {
        if text.contains("HOST-WATCHDOG]") { return "The graphics stopped responding, so the game was closed." }
        if text.contains("A multiplayer session is already running") { return "Close your other Online session first." }
        if text.contains("failed verification") { return "Check the installed files in Setup and verify Online." }
        // Third-party error lines can contain usernames, absolute paths and session data.
        return multiplayer ? "Online closed (code \(code)). Check the client in Setup." :
                             "The game closed unexpectedly (code \(code))."
    }
}

/// Keep user-entered join details off the launcher helper's command line.
/// A single short request fits in an empty pipe before spawning the child.
struct OnlineLaunch {
    let arguments: [String]
    let session: String
    private let payload: Data

    init?(layer: URL, address: String, player: String, session: String, client: CommunityBuild, display: [String]) {
        guard OnlineName.validated(player) == player, CommunityServers.validAddress(address),
              UUID(uuidString: session) != nil,
              let data = try? JSONEncoder().encode(["name": player, "address": address]),
              data.count <= 512 else { return nil }
        self.session = session
        self.arguments = ["--layer", layer.path, "--join-stdin", "--session", session, "--client", client.rawValue] + display
        payload = data
    }

    func input() throws -> Pipe {
        let pipe = Pipe()
        try pipe.fileHandleForWriting.write(contentsOf: payload)
        try pipe.fileHandleForWriting.close()
        return pipe
    }
}
