// From ETA (mac/App/CheckUpdate.swift, MIT: sender/LICENSE-ETA), with BAE's own name, repository and installer.
// "Check for Update" beside the receiver, and "Check for Updates…" in the menu for BAE itself: look for a newer version
// on GitHub, and get it. Only when the user presses them; nothing here runs by itself. The request says nothing about the
// user, the Mac or the receiver. SPDX-License-Identifier: MIT
import CryptoKit
import SwiftUI

enum Releases {
    /// Where each system's releases are (rx_system -> GitHub repository). Others can't be updated over the network yet.
    static let repos = ["beta-os": "etaaudio/beta-os"]
    static let maxSize = 256 << 20   // etad's limit too

    struct File: Equatable { var url: URL, sha256: String }

    enum Found: Equatable {
        case upToDate
        case new(version: String, test: Bool, file: File)
        case noFile(version: String)   // newer, but it can only be written to a card
        case failed(String)
    }

    /// 1.2.0-beta.3 < 1.2.0-beta.10 < 1.2.0 < 1.10.0
    static func older(_ a: String, _ b: String) -> Bool {
        let x = a.split(separator: "-", maxSplits: 1).map(String.init), y = b.split(separator: "-", maxSplits: 1).map(String.init)
        guard let m = x.first, let n = y.first else { return false }
        let r = m.compare(n, options: .numeric)
        if r != .orderedSame { return r == .orderedAscending }
        if x.count != y.count { return x.count > y.count }   // a test version comes before its release
        return x.count > 1 && x[1].compare(y[1], options: .numeric) == .orderedAscending
    }

    static func update(_ name: String, _ version: String) -> Bool { name.hasSuffix(".update") }
    static func installer(_ name: String, _ version: String) -> Bool { name == "eta-bae-\(version)-macOS.pkg" }

    /// The newest version to offer. GitHub's "latest" is the newest stable one; whatever is newer than that, or named like
    /// a test version, is a test version. A stable version is offered stable ones only.
    static func pick(latest: String?, feed: [String], running: String) -> (version: String, test: Bool)? {
        let ok = { (v: String) in v.range(of: "^[0-9]+(\\.[0-9]+)*(-[0-9A-Za-z.]+)?$", options: .regularExpression) != nil }
        let stable = latest.flatMap { ok($0) && !$0.contains("-") ? $0 : nil }
        let isTest = { (v: String) in v.contains("-") || stable.map { older($0, v) } ?? true }
        let from = (stable.map { [$0] } ?? []) + (isTest(running) ? feed.filter(ok) : [])
        return from.filter { older(running, $0) }.max(by: older).map { ($0, isTest($0)) }
    }

    /// The versions in GitHub's feed of releases
    static func versions(_ feed: String) -> [String] {
        feed.matches(of: #/<id>tag:github\.com,2008:Repository/[0-9]+/v([^<]+)</id>/#).map { String($0.1) }
    }

    /// The file and its checksum in a release's SHA256SUMS ("<sum>  <name>" on each line)
    static func listed(_ sums: String, repo: String, version v: String, file wanted: (String, String) -> Bool) -> File? {
        for l in sums.split(whereSeparator: \.isNewline) {
            let f = l.split(separator: " ", omittingEmptySubsequences: true).map(String.init)
            guard f.count == 2 else { continue }
            let name = f[1].hasPrefix("*") ? String(f[1].dropFirst()) : f[1]
            if wanted(name, v) { return file(name, f[0], repo, v) }
        }
        return nil
    }

    /// The same from GitHub's description of one release, for those without a SHA256SUMS
    static func described(_ json: Data, repo: String, version v: String, file wanted: (String, String) -> Bool) -> File? {
        let r = (try? JSONSerialization.jsonObject(with: json)) as? [String: Any]
        guard let a = (r?["assets"] as? [[String: Any]])?.first(where: { wanted($0["name"] as? String ?? "", v) }),
              let sum = a["digest"] as? String, sum.hasPrefix("sha256:") else { return nil }
        return file(a["name"] as? String ?? "", String(sum.dropFirst(7)), repo, v)
    }

    private static func file(_ name: String, _ sum: String, _ repo: String, _ v: String) -> File? {
        guard name.wholeMatch(of: #/[0-9A-Za-z._-]+/#) != nil, sum.wholeMatch(of: #/[0-9a-fA-F]{64}/#) != nil else { return nil }
        return URL(string: "https://github.com/\(repo)/releases/download/v\(v)/\(name)").map { File(url: $0, sha256: sum.lowercased()) }
    }

    /// No cookies, nothing kept, and no name of this Mac or its system.
    static let session: URLSession = {
        let c = URLSessionConfiguration.ephemeral
        c.httpAdditionalHeaders = ["User-Agent": "BAE", "Accept-Language": "en"]
        c.timeoutIntervalForRequest = 15
        return URLSession(configuration: c)
    }()

    static func why(_ e: Error) -> String {
        [.notConnectedToInternet, .cannotFindHost, .networkConnectionLost, .dnsLookupFailed].contains((e as? URLError)?.code)
            ? "No internet connection." : "GitHub isn't answering. Try again later."
    }

    /// GitHub's hourly limit for one internet address, used up: also by others who share it.
    static func refused(_ code: Int, reset: String?) -> String {
        guard code == 403 || code == 429, let t = reset.flatMap(Double.init) else { return "GitHub refused to answer (\(code)). Try again later." }
        return "GitHub is busy for your internet connection. Try again after \(Date(timeIntervalSince1970: t + 60).formatted(date: .omitted, time: .shortened))."
    }

    /// The feed, the latest release and SHA256SUMS are plain pages without an hourly limit; only a release without SHA256SUMS needs the API.
    static func check(repo: String?, running: String, file wanted: (String, String) -> Bool = update) async -> Found {
        guard let repo, let base = URL(string: "https://github.com/\(repo)/releases") else { return .failed("This receiver can't be updated from here.") }
        do {
            var head = URLRequest(url: base.appendingPathComponent("latest"))
            head.httpMethod = "HEAD"
            let ask = head
            async let l = session.data(for: ask), f = session.data(from: base.appendingPathExtension("atom"))
            let (latest, feed) = try await (l.1, f)
            let code = (feed.1 as? HTTPURLResponse)?.statusCode ?? 0
            guard code == 200 else { return .failed(refused(code, reset: nil)) }
            // it leads to .../releases/tag/v1.2.0; without a stable release it doesn't
            let tag = latest.url.flatMap { $0.deletingLastPathComponent().lastPathComponent == "tag" ? $0.lastPathComponent : nil }
            guard let n = pick(latest: tag.flatMap { $0.hasPrefix("v") ? String($0.dropFirst()) : nil }, feed: versions(String(decoding: feed.0, as: UTF8.self)), running: running) else { return .upToDate }
            let got: File?
            let (sums, r) = try await session.data(from: base.appendingPathComponent("download/v\(n.version)/SHA256SUMS"))
            if (r as? HTTPURLResponse)?.statusCode == 200 { got = listed(String(decoding: sums, as: UTF8.self), repo: repo, version: n.version, file: wanted) } else {
                guard let api = URL(string: "https://api.github.com/repos/\(repo)/releases/tags/v\(n.version)") else { return .noFile(version: n.version) }
                let (d, a) = try await session.data(from: api)
                let h = a as? HTTPURLResponse, code = h?.statusCode ?? 0
                guard code == 200 || code == 404 else { return .failed(refused(code, reset: h?.value(forHTTPHeaderField: "X-RateLimit-Reset"))) }
                got = described(d, repo: repo, version: n.version, file: wanted)
            }
            return got.map { .new(version: n.version, test: n.test, file: $0) } ?? .noFile(version: n.version)
        } catch { return .failed(why(error)) }
    }

    /// The file in a folder of its own, checked against GitHub's checksum, or the error.
    static func get(_ f: File) async -> (file: URL?, error: String?) {
        do {
            let (tmp, r) = try await session.download(from: f.url)
            let code = (r as? HTTPURLResponse)?.statusCode ?? 0
            guard code == 200 else { return (nil, "GitHub didn't give the file (\(code)). Try again later.") }
            guard r.expectedContentLength <= maxSize else { return (nil, "The file is far too large.") }
            guard SHA256.hash(data: try Data(contentsOf: tmp)).map({ String(format: "%02x", $0) }).joined() == f.sha256 else {
                return (nil, "The download is damaged. Try again.")
            }
            let to = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
            try FileManager.default.createDirectory(at: to, withIntermediateDirectories: true)
            let file = to.appendingPathComponent(f.url.lastPathComponent)
            try FileManager.default.moveItem(at: tmp, to: file)
            return (file, nil)
        } catch { return (nil, error is URLError ? why(error) : "The file couldn't be saved on this Mac.") }
    }
}

/// Under the receiver in the panel: its version, the button, what it found, and the update itself.
struct CheckUpdate: View {
    @ObservedObject var p: Player
    let name: String, caption: String, toggle: AnyView
    @State private var found: Releases.Found?
    @State private var foundFor = ""      // the system and version it was found for: another receiver starts afresh
    @State private var checking = false
    @State private var getting: String?   // the version being downloaded
    @State private var error: String?
    @State private var started = false    // from this row: an older update's failure isn't shown

    struct Row: Equatable { var title: String, note: String, red = false, button: String? = nil, spin = false }

    var system: String { p.status["rx_system"] as? String ?? "" }
    var running: String { p.status["rx_version"] as? String ?? "" }

    var body: some View {
        let f = foundFor == system + running ? found : nil
        let r: Row? = Releases.repos[system] == nil ? nil : Self.row(p.status, found: f, checking: checking, getting: getting, error: error, started: started)
        HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 2) {
                Text(name)
                if !caption.isEmpty { small(caption) }
                if let r, r.note != "Installed" {   // the version only once the button was pressed
                    small(r.title)
                    if !["Up to date", "Checking"].contains(r.note) { small(r.note, red: r.red) }
                }
            }
            Spacer(minLength: 0)
            if let r {
                if r.spin { ProgressView().controlSize(.small) }
                if let b = r.button { Button(r.note == "Up to date" ? r.note : b) { if b == "Install" { install() } else { check() } }.controlSize(.small).fixedSize().help(b) }
            }
            toggle
        }
    }

    func small(_ text: String, red: Bool = false) -> some View {
        Text(text).font(.caption).monospacedDigit().foregroundStyle(red ? AnyShapeStyle(.red) : AnyShapeStyle(.secondary)).fixedSize(horizontal: false, vertical: true)
    }

    /// What the row says. The status comes from etad: an update from a dropped file shows here too.
    static func row(_ st: [String: Any], found: Releases.Found?, checking: Bool, getting: String?, error: String?, started: Bool) -> Row {
        let system = st["rx_system"] as? String ?? "", now = "\(UpdateReceiver.names[system] ?? system) \(st["rx_version"] as? String ?? "")"
        let u = st["update"] as? [String: Any], state = u?["state"] as? String ?? ""
        if let v = getting { return Row(title: "Updating to \(v)…", note: "Downloading it", spin: true) }
        if let u, !UpdateReceiver.ended.contains(state) {
            let pc = state == "sending" ? " \(u["percent"] as? Int ?? 0)%" : ""
            return Row(title: "Updating to \(u["version"] as? String ?? "")…\(pc)", note: "Leave the receiver switched on.", spin: true)
        }
        if checking { return Row(title: now, note: "Checking", spin: true) }
        if case .new(let v, let test, _) = found {
            return Row(title: "\(v) is available", note: error ?? (test ? "Test version. " : "") + "The music stops for about a minute.", red: error != nil, button: "Install")
        }
        let check = "Check for Update"
        if let error { return Row(title: now, note: error, red: true, button: check) }
        switch found {
        case .upToDate: return Row(title: now, note: "Up to date", button: check)
        case .noFile(let v): return Row(title: now, note: "\(v) is available, but not as an update. Write it to the card by hand.", button: check)
        case .failed(let e): return Row(title: now, note: e, button: check)
        default: break
        }
        if started, state == "failed" { return Row(title: now, note: u?["error"] as? String ?? "The update failed.", red: true, button: check) }
        return Row(title: now, note: started && state == "done" ? "Up to date" : "Installed", button: check)
    }

    func check() {
        let s = system, r = running
        checking = true; error = nil; found = nil; started = false
        Task { found = await Releases.check(repo: Releases.repos[s], running: r); foundFor = s + r; checking = false }
    }

    /// Gets the file and starts: the row has said that the music stops. etad checks the file before it stops anything.
    func install() {
        guard case .new(let v, _, let file) = found else { return }
        getting = v; error = nil
        Task {
            let r = await Releases.get(file)
            var why = r.error
            if let f = r.file {
                let t = await Task.detached { () -> (error: String?, status: [String: Any]) in
                    let e = Etad.update(f, ask: false).error
                    try? FileManager.default.removeItem(at: f.deletingLastPathComponent())   // etad has read it whole
                    return (e, Etad.ask("status"))
                }.value
                why = t.error
                if why == nil { p.status = t.status; started = true; found = nil }
            }
            error = why; getting = nil
        }
    }
}

/// "Check for Updates…" in the BAE Player menu: BAE itself (this app, its driver and service). macOS's Installer installs it.
@MainActor final class PlayerUpdate: ObservableObject {
    @Published private(set) var busy = false
    static let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "0"

    func check() {
        busy = true
        Task {
            defer { busy = false }
            switch await Releases.check(repo: "etaaudio/bae-sender", running: Self.version, file: Releases.installer) {
            case .upToDate: say("BAE is up to date", "You have version \(Self.version).")
            case .noFile(let v): say("BAE \(v) is available", "It has no installer for this Mac. You have version \(Self.version).")
            case .failed(let e): say("Couldn't check for updates", e)
            case .new(let v, let test, let file):
                guard say("BAE \(v) is available", "\(test ? "It is a test version. " : "")You have version \(Self.version).\n\nmacOS's Installer opens. It asks for your password, the music stops for a moment, and BAE Player opens again. Pairing and settings stay.",
                          ["Install", "Not Now"]) else { return }
                if let u = (Etad.ask("status")["update"] as? [String: Any])?["state"] as? String, !UpdateReceiver.ended.contains(u) {
                    say("The receiver is being updated", "Wait until that is done, then update BAE."); return
                }
                let r = await Releases.get(file)
                guard let pkg = r.file else { say("Couldn't get the update", r.error ?? ""); return }
                if !NSWorkspace.shared.open(pkg) { say("Couldn't open the installer", "Nothing was changed.") }   // its postinstall closes BAE Player and opens the new one
            }
        }
    }

    /// True for the first button
    @discardableResult private func say(_ title: String, _ text: String, _ buttons: [String] = ["OK"]) -> Bool {
        let a = NSAlert()
        a.messageText = title
        a.informativeText = text
        buttons.forEach { a.addButton(withTitle: $0) }
        return a.runModal() == .alertFirstButtonReturn
    }
}
