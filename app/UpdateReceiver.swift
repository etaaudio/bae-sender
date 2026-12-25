// From ETA (mac/App/UpdateReceiver.swift, MIT: sender/LICENSE-ETA); its Etad is baed here.
// Gives the receiver a new system from a file the user picks (SPEC 7.5). baed does the sending; this shows it.
// SPDX-License-Identifier: MIT
import SwiftUI
import UniformTypeIdentifiers
import XPC

enum Etad {
    /// The panel's status, straight from baed
    static func ask(_ what: String) -> [String: Any] {
        let m = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(m, "type", what)
        guard case let r = reply(m), xpc_get_type(r) == XPC_TYPE_DICTIONARY, let c = xpc_dictionary_get_string(r, "json"),
              let j = try? JSONSerialization.jsonObject(with: Data(String(cString: c).utf8)) as? [String: Any] else { return [:] }
        return j["sender"] as? [String: Any] ?? [:]
    }

    private static func reply(_ m: xpc_object_t) -> xpc_object_t {
        let c = xpc_connection_create_mach_service("com.etaaudio.baed.app", nil, 0)
        xpc_connection_set_event_handler(c) { _ in }
        xpc_connection_resume(c)
        defer { xpc_connection_cancel(c) }
        return xpc_connection_send_message_with_reply_sync(c, m)
    }

    /// Hands an update file to baed. ask: starts nothing, only says which version it would install. The version, or the error.
    static func update(_ url: URL, ask: Bool) -> (version: String?, error: String?) {
        let fd = open(url.path, O_RDONLY)
        guard fd >= 0 else { return (nil, "The file can't be read.") }
        let m = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(m, "type", "update")
        xpc_dictionary_set_bool(m, "ask", ask)
        xpc_dictionary_set_fd(m, "fd", fd)
        close(fd)   // XPC keeps its own copy
        let r = reply(m)
        guard xpc_get_type(r) == XPC_TYPE_DICTIONARY else { return (nil, "BAE's background service isn't running.") }
        if let e = xpc_dictionary_get_string(r, "error") { return (nil, String(cString: e)) }
        return (xpc_dictionary_get_string(r, "version").map { String(cString: $0) }, nil)
    }
}

struct UpdateReceiver: View {
    @ObservedObject var p: Player
    @Binding var file: URL?   // dropped on the window or picked here
    @Environment(\.dismiss) private var dismiss
    @State private var version: String?   // what the file would install, once etad has read it
    @State private var error: String?
    @State private var started = false    // here: an older update's result isn't shown
    @State private var asked = false
    @State private var dropping = false

    static let names = ["beta-os": "βETA OS", "lyte-os": "Lyte OS", "ode-os": "ODE"]
    static let ended = ["done", "failed"]
    var system: String { let s = p.status["rx_system"] as? String ?? ""; return Self.names[s] ?? s }
    var running: String { p.status["rx_version"] as? String ?? "" }
    var update: [String: Any]? {
        guard let u = p.status["update"] as? [String: Any], started || !Self.ended.contains(u["state"] as? String ?? "") else { return nil }
        return u
    }
    var busy: Bool { update.map { !Self.ended.contains($0["state"] as? String ?? "") } ?? false }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Update the receiver").font(.title3.bold())
            if let u = update { progress(u) } else { choose }
            HStack {
                Spacer()
                Button(update == nil && version != nil ? "Cancel" : "Close") { dismiss() }.keyboardShortcut(.cancelAction)
                if update == nil, let f = file, version != nil {
                    Button("Stop music and update") { start(f) }.buttonStyle(.borderedProminent).disabled(asked)
                }
            }
        }
        .padding(20).frame(width: 420)
        .task(id: file) { await look() }
    }

    @ViewBuilder var choose: some View {
        let name = p.status["receiver"] as? String ?? ""
        if system.isEmpty {
            Text(p.status["paired"] as? Bool == true ? "\(name.isEmpty ? "This receiver" : name) can't be updated from here. Write its card by hand once, with a newer version."
                                                     : "No receiver is connected.").fixedSize(horizontal: false, vertical: true)
        } else {
            LabeledContent(name.isEmpty ? "Receiver" : name, value: "\(system) \(running)")
            if let version {
                Label("\(system) \(running) becomes \(version)", systemImage: "arrow.right.circle.fill").font(.headline)
                Text("The music stops, and the receiver restarts. It takes about a minute. If the new version doesn't work, the old one comes back by itself.")
                    .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            Button(file == nil ? "Choose an update file…" : "Choose another file…") { pick() }
                .frame(maxWidth: .infinity, minHeight: 54)
                .overlay { RoundedRectangle(cornerRadius: 8).stroke(dropping ? AnyShapeStyle(.tint) : AnyShapeStyle(.quaternary), style: StrokeStyle(lineWidth: 2, dash: [6])) }
                .onDrop(of: [.fileURL], isTargeted: $dropping) { providers in
                    _ = providers.first?.loadObject(ofClass: URL.self) { u, _ in if let u { Task { @MainActor in file = u } } }
                    return true
                }
        }
        if let error { Label(error, systemImage: "xmark.octagon.fill").foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
    }

    @ViewBuilder func progress(_ u: [String: Any]) -> some View {
        let st = u["state"] as? String ?? "", new = u["version"] as? String ?? ""
        switch st {
        case "done": Label("Done. The receiver runs version \(new).", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
        case "failed": Label(u["error"] as? String ?? "The update failed.", systemImage: "xmark.octagon.fill").foregroundStyle(.red)
                .fixedSize(horizontal: false, vertical: true)
        case "sending":
            let pc = u["percent"] as? Int ?? 0
            ProgressView(value: Double(pc), total: 100) { Text("Sending version \(new)") } currentValueLabel: { Text("\(pc)%").monospacedDigit() }
        default:
            ProgressView { Text(["writing": "The receiver writes its card", "restarting": "The receiver restarts", "keeping": "The new version runs; keeping it"][st] ?? "Asking the receiver") }
                .frame(maxWidth: .infinity)
        }
        if busy { Text("Leave the receiver switched on.").foregroundStyle(.secondary) }
    }

    func pick() {
        let o = NSOpenPanel()
        o.allowedContentTypes = [UTType(filenameExtension: "update") ?? .data]
        if o.runModal() == .OK { file = o.url }
    }

    /// etad says what the file is, or why it isn't one for this receiver.
    func look() async {
        version = nil; error = nil
        guard !busy, let f = file else { return }
        let r = await Task.detached { Etad.update(f, ask: true) }.value
        if !Task.isCancelled { version = r.version; error = r.error }
    }

    func start(_ f: URL) {
        asked = true
        Task {
            let r = await Task.detached { () -> (error: String?, status: [String: Any]) in (Etad.update(f, ask: false).error, Etad.ask("status")) }.value
            asked = false
            if let e = r.error { version = nil; error = e } else { p.status = r.status; started = true }
        }
    }
}
