// app/CheckUpdate.swift: which release is offered. From ETA's test (MIT: sender/LICENSE-ETA). make check. With "live" it also asks GitHub itself.
// SPDX-License-Identifier: MIT
import AppKit
import SwiftUI

// Stand-in for AudioEngine
@MainActor final class Player: ObservableObject { @Published var status: [String: Any] = [:]; func poll() {} }

let repo = "etaaudio/beta-os"
var bad = 0
func expect(_ what: String, _ running: String, _ feed: [String], latest: String?, _ want: String) {
    let n = Releases.pick(latest: latest, feed: feed, running: running), got = n.map { $0.version + ($0.test ? " test" : "") } ?? "up to date"
    if got != want { bad += 1; print("FAIL \(what): \(got), not \(want)") }
}
func ck(_ what: String, _ ok: Bool) { if !ok { bad += 1; print("FAIL \(what)") } }

@main struct Test {
    @MainActor static func main() async {
        let b2 = "1.2.0-beta.2", b3 = "1.2.0-beta.3", b10 = "1.2.0-beta.10", s = "1.2.0", old = "1.1.0"
        expect("a newer test version", b2, [b3, b2, old], latest: old, "1.2.0-beta.3 test")
        expect("the same", b3, [b3, b2, old], latest: old, "up to date")
        expect("10 comes after 3, in any order", b3, [old, b10, b3], latest: old, "1.2.0-beta.10 test")
        expect("the release comes after its test versions", b10, [b10, s], latest: s, "1.2.0")
        expect("and never the way back", s, [b10, s], latest: s, "up to date")
        expect("stable: no test versions", old, [b10, old], latest: old, "up to date")
        expect("stable: the next stable one", old, ["1.3.0-beta.1", s, old], latest: s, "1.2.0")
        expect("stable: not a newer one that isn't the latest", old, ["1.3.0", old], latest: old, "up to date")
        expect("1.10 comes after 1.9", "1.9.0", ["1.10.0"], latest: "1.10.0", "1.10.0")
        expect("the latest isn't in the feed any more", "1.9.0-beta.1", ["1.8.0"], latest: "1.10.0", "1.10.0")
        expect("strange names", b2, ["next", "9.9 &lt;b&gt;", "../../9", "9.9/x"], latest: "9.9 x", "up to date")
        expect("no stable release yet", "0.1.0", ["0.2.0"], latest: nil, "0.2.0 test")
        expect("no releases", old, [], latest: nil, "up to date")
        // ETA itself: its test versions are named like stable ones
        expect("ETA: a test version is offered the next one", "1.1.7", ["1.1.8", "1.1.7", old], latest: old, "1.1.8 test")
        expect("ETA: the stable one isn't", old, ["1.1.8", "1.1.7", old], latest: old, "up to date")
        expect("ETA: an old test version gets the stable one", "1.1.7", ["1.1.8", s], latest: s, "1.2.0")
        ck("the feed", Releases.versions("<id>tag:github.com,2008:https://github.com/x/y/releases</id>\n<id>tag:github.com,2008:Repository/15/v1.2.0-beta.3</id>\n<id>tag:github.com,2008:Repository/15/beta</id><id>tag:github.com,2008:Repository/15/v1.1.0</id>") == [b3, old])
        let sum = String(repeating: "0a", count: 32)
        let pkg = "eta-bae-1.1.8-macOS.pkg"
        let sums = "\(sum)  eta-bae-1.1.8-macOS.dmg\n\(sum)  eta-bae-1.1.8-macOS.pkg\n"
        func listed(_ t: String, _ v: String = "1.1.8", _ w: (String, String) -> Bool = Releases.installer) -> Releases.File? { Releases.listed(t, repo: "etaaudio/bae-sender", version: v, file: w) }
        ck("the installer", listed(sums) == .init(url: URL(string: "https://github.com/etaaudio/bae-sender/releases/download/v1.1.8/\(pkg)")!, sha256: sum))
        ck("no installer", listed(sums, "1.1.9") == nil && listed("") == nil)
        ck("a bad checksum", listed("123  \(pkg)") == nil && listed("\(sum.dropLast())g  \(pkg)") == nil)
        ck("a file from elsewhere", listed("\(sum)  ../../x.update", "1.1.8", Releases.update) == nil && listed("\(sum)  https://example.com/x.update", "1.1.8", Releases.update) == nil)
        func described(_ digest: Any?, _ name: String = "beta-os-1.2.0.update") -> Releases.File? {
            var a: [String: Any] = ["name": name, "browser_download_url": "https://example.com/x"]; a["digest"] = digest
            return Releases.described(try! JSONSerialization.data(withJSONObject: ["assets": [["name": "card.img.xz"], a]]), repo: repo, version: s, file: Releases.update)
        }
        ck("GitHub's description", described("sha256:\(sum)")?.url.absoluteString == "https://github.com/\(repo)/releases/download/v1.2.0/beta-os-1.2.0.update")
        ck("no checksum there, or no file", described(nil) == nil && described("sha256:") == nil && described("sha256:\(sum)", "x.img") == nil)
        ck("not a description", Releases.described(Data("[1]".utf8), repo: repo, version: s, file: Releases.update) == nil)
        ck("refused", Releases.refused(403, reset: "1798250000").contains("Try again after ") && Releases.refused(500, reset: nil) == "GitHub refused to answer (500). Try again later.")
        func row(_ what: String, _ st: [String: Any] = [:], _ f: Releases.Found? = nil, getting: String? = nil, error: String? = nil, started: Bool = false, want: String) {
            let r = CheckUpdate.row(["rx_system": "beta-os", "rx_version": "1.2.0-beta.2"].merging(st) { $1 }, found: f, checking: false, getting: getting, error: error, started: started)
            let got = "\(r.title) / \(r.note) / \(r.button ?? "-")"
            if got != want { bad += 1; print("FAIL \(what): \(got)") }
        }
        func up(_ s: String, _ v: String = "1.2.0-beta.2") -> [String: Any] { ["rx_version": v, "update": ["state": s, "version": "1.2.0-beta.3", "percent": 42, "error": "It went back."] as [String: Any]] }
        let new = Releases.Found.new(version: "1.2.0-beta.3", test: true, file: .init(url: URL(string: "https://x")!, sha256: "")), c = "Check for update"
        row("nothing pressed", want: "βETA OS 1.2.0-beta.2 / Installed / \(c)")
        row("found", [:], new, want: "1.2.0-beta.3 is available / Test version. The music stops for about a minute. / Install")
        row("found, but the download failed", [:], new, error: "No internet connection.", want: "1.2.0-beta.3 is available / No internet connection. / Install")
        row("downloading", [:], new, getting: "1.2.0-beta.3", want: "Updating to 1.2.0-beta.3… / Downloading it / -")
        row("sending", up("sending"), started: true, want: "Updating to 1.2.0-beta.3… 42% / Leave the receiver switched on. / -")
        row("restarting, from a dropped file", up("restarting"), want: "Updating to 1.2.0-beta.3… / Leave the receiver switched on. / -")
        row("done", up("done", "1.2.0-beta.3"), started: true, want: "βETA OS 1.2.0-beta.3 / Up to date / \(c)")
        row("went back", up("failed"), started: true, want: "βETA OS 1.2.0-beta.2 / It went back. / \(c)")
        row("an older failure", up("failed"), want: "βETA OS 1.2.0-beta.2 / Installed / \(c)")
        let args = CommandLine.arguments
        if args.count == 2, args[1] == "live" {   // pages without an hourly limit
            for v in ["1.2.0-beta.3", "1.1.0"] { print("live, running \(v): \(await Releases.check(repo: repo, running: v))") }
            for v in ["1.1.1", "1.1.1-beta.1", "1.1.0", "0.5.0"] { print("live, BAE \(v): \(await Releases.check(repo: "etaaudio/bae-sender", running: v, file: Releases.installer))") }
            print("no such file: \(await Releases.get(.init(url: URL(string: "https://github.com/\(repo)/releases/download/v1.2.0-beta.3/none.update")!, sha256: "")).error ?? "?")")
        }
        // counts towards the 60 an hour of this internet address, and the user's own button needs those
        if args.count == 2, args[1] == "limited" { print("live, running \(b2): \(await Releases.check(repo: repo, running: b2))") }
        print(bad == 0 ? "ok   Check for update: offers the right release" : "\(bad) failed")
        exit(bad == 0 ? 0 : 1)
    }
}
