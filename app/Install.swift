// BAE's system parts (the BAE driver, baed and its launchd job), installed by BAE Player itself:
// the DMG is drag-to-Applications, and the app carries the parts in Contents/Resources/Install.
// SPDX-License-Identifier: MPL-2.0
// installer/install.sh does the work, run with an administrator's password through macOS's own
// prompt (AppleScript's "with administrator privileges"); the .pkg and `make install` run the same script.
import AppKit
import Foundation

@MainActor
final class SystemParts: ObservableObject {
    enum State: Equatable { case ok, missing, outdated, newerInstalled, notInApplications }

    @Published private(set) var state: State = .ok
    @Published private(set) var busy = false
    @Published private(set) var error: String?

    private let bundled = Bundle.main.resourceURL!.appendingPathComponent("Install")
    private static let support = URL(fileURLWithPath: "/Library/Application Support/BAE")
    private static let driverBinary = "BAE.driver/Contents/MacOS/BAE"

    init() { refresh() }

    /// Missing if any part isn't installed, outdated if an installed one differs from this app's copy
    /// (byte for byte: a rebuild at the same version counts), otherwise ok.
    func refresh() {
        let fm = FileManager.default
        // Build numbers (seconds since 1970 at `make app`): never offer to install parts older than the
        // installed ones. An older BAE Player once "updated" to its older baed, which misread newer settings.
        let mine = Self.build(bundled.appendingPathComponent("build")), theirs = Self.build(Self.support.appendingPathComponent("build"))
        let installed = [
            (bundled.appendingPathComponent("baed"), Self.support.appendingPathComponent("baed")),
            (bundled.appendingPathComponent(Self.driverBinary), URL(fileURLWithPath: "/Library/Audio/Plug-Ins/HAL/\(Self.driverBinary)")),
        ]
        let jobThere = fm.fileExists(atPath: "/Library/LaunchDaemons/com.etaaudio.baed.plist")
        if installed.contains(where: { !fm.fileExists(atPath: $0.1.path) }) || !jobThere {
            // Only from Applications: installing from the DMG would leave the app on a disk image.
            state = Bundle.main.bundlePath.hasPrefix("/Volumes/") ? .notInApplications : .missing
        } else if let mine, let theirs, mine < theirs {
            state = .newerInstalled
        } else if installed.contains(where: { fm.contentsEqual(atPath: $0.0.path, andPath: $0.1.path) == false }) {
            state = .outdated
        } else {
            state = .ok
        }
    }

    private static func build(_ url: URL) -> Int? {
        (try? String(contentsOf: url, encoding: .utf8)).flatMap { Int($0.trimmingCharacters(in: .whitespacesAndNewlines)) }
    }

    func install() {
        run(script: bundled.appendingPathComponent("install.sh").path, arg: bundled.path,
            prompt: "BAE Player wants to install BAE's audio driver and its background service.") { [weak self] ok in
            self?.refresh()
            _ = ok
        }
    }

    /// Asks, then removes the driver, baed, BAE's settings and this app (installer/uninstall.sh), and quits.
    func uninstall() {
        let a = NSAlert()
        a.messageText = "Uninstall BAE?"
        a.informativeText = "This removes the BAE output, its background service, BAE's settings and BAE Player. ETA stays installed. If you put BAE back later, pair it on the receiver again."
        a.addButton(withTitle: "Uninstall")
        a.addButton(withTitle: "Cancel")
        a.buttons[0].hasDestructiveAction = true
        guard a.runModal() == .alertFirstButtonReturn else { return }
        run(script: Self.support.appendingPathComponent("uninstall.sh").path, arg: Bundle.main.bundlePath,
            fallback: bundled.appendingPathComponent("uninstall.sh").path,
            prompt: "BAE Player wants to remove BAE from this Mac.") { ok in
            if ok { NSApp.terminate(nil) }
        }
    }

    /// `sh <script> <arg>` as root, through macOS's administrator prompt, off the main thread.
    private func run(script: String, arg: String, fallback: String? = nil, prompt: String, done: @escaping @MainActor (Bool) -> Void) {
        let path = FileManager.default.fileExists(atPath: script) ? script : (fallback ?? script)
        busy = true
        error = nil
        let source = "do shell script \"sh \" & quoted form of \(Self.literal(path)) & \" \" & quoted form of \(Self.literal(arg)) " +
                     "with prompt \(Self.literal(prompt)) with administrator privileges"
        DispatchQueue.global(qos: .userInitiated).async {
            var info: NSDictionary?
            NSAppleScript(source: source)?.executeAndReturnError(&info)
            let code = info?[NSAppleScript.errorNumber] as? Int
            let message = info?[NSAppleScript.errorMessage] as? String
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.busy = false
                    if let code, code != -128 { self.error = message ?? "error \(code)" }   // -128: the password prompt was cancelled
                    done(info == nil)
                }
            }
        }
    }

    /// An AppleScript string literal for s.
    private static func literal(_ s: String) -> String {
        "\"" + s.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"") + "\""
    }
}
