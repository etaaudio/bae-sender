// BAE Player's link to baed, the daemon that runs BAE's effects and sends to the receiver.
// SPDX-License-Identifier: MPL-2.0
// Design: docs/designs/eta-bae.md, revision 6. The BAE driver hands what apps play to baed directly
// (as ETA's driver does to etad), so BAE Player takes no audio and needs no permission: it sends
// settings to baed over XPC and shows baed's status. Everything here runs on the main queue.
import AppKit
import CoreAudio
import Foundation
import SystemConfiguration
import XPC

let etaUID = "com.etaaudio.device"
let baeUID = "com.etaaudio.bae.device"
private let system = AudioObjectID(kAudioObjectSystemObject)

// MARK: - Core Audio property helpers (choosing the Mac's output)

func addr(_ sel: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress(mSelector: sel, mScope: scope, mElement: kAudioObjectPropertyElementMain)
}

func get<T>(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ initial: T) -> T? {
    var a = addr(sel), v = initial, size = UInt32(MemoryLayout<T>.size)
    return AudioObjectGetPropertyData(obj, &a, 0, nil, &size, &v) == noErr ? v : nil
}

func getIDs(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector) -> [AudioObjectID] {
    var a = addr(sel), size: UInt32 = 0
    guard AudioObjectGetPropertyDataSize(obj, &a, 0, nil, &size) == noErr, size > 0 else { return [] }
    var ids = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.size)
    return AudioObjectGetPropertyData(obj, &a, 0, nil, &size, &ids) == noErr ? ids : []
}

func getString(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector) -> String? {
    var a = addr(sel), size = UInt32(MemoryLayout<CFString?>.size)
    var s: Unmanaged<CFString>?
    guard AudioObjectGetPropertyData(obj, &a, 0, nil, &size, &s) == noErr, let s else { return nil }
    return s.takeRetainedValue() as String
}

func device(_ uid: String) -> AudioObjectID? {
    getIDs(system, kAudioHardwarePropertyDevices).first { getString($0, kAudioDevicePropertyDeviceUID) == uid }
}

func defaultOutput() -> AudioObjectID { get(system, kAudioHardwarePropertyDefaultOutputDevice, AudioObjectID(0)) ?? 0 }

@discardableResult
func setDefaultOutput(_ d: AudioObjectID) -> OSStatus {
    var a = addr(kAudioHardwarePropertyDefaultOutputDevice), v = d
    return AudioObjectSetPropertyData(system, &a, 0, nil, UInt32(MemoryLayout<AudioObjectID>.size), &v)
}

// MARK: - Network interfaces for the sender

/// Interfaces with an IPv6 link-local address that are up: where the receiver can be.
func linkLocalInterfaces() -> [String] {
    var head: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&head) == 0, let first = head else { return [] }
    defer { freeifaddrs(head) }
    var names: [String] = []
    for p in sequence(first: first, next: { $0.pointee.ifa_next }) {
        let i = p.pointee
        guard let sa = i.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET6), i.ifa_flags & UInt32(IFF_UP | IFF_RUNNING) == UInt32(IFF_UP | IFF_RUNNING),
              i.ifa_flags & UInt32(IFF_LOOPBACK) == 0 else { continue }
        let name = String(cString: i.ifa_name)
        guard name.hasPrefix("en") else { continue }   // Ethernet and Wi-Fi; not awdl, llw, utun, bridge
        let a = sa.withMemoryRebound(to: sockaddr_in6.self, capacity: 1) { $0.pointee.sin6_addr }
        if a.__u6_addr.__u6_addr8.0 == 0xfe, a.__u6_addr.__u6_addr8.1 & 0xc0 == 0x80, !names.contains(name) { names.append(name) }
    }
    return names
}

/// Each interface's name in System Settings ("Wi-Fi", "USB 10/100/1000 LAN"), by BSD name.
func interfaceLabels() -> [String: String] {
    var d: [String: String] = [:]
    for i in SCNetworkInterfaceCopyAll() as? [SCNetworkInterface] ?? [] {
        if let n = SCNetworkInterfaceGetBSDName(i) as String?, let l = SCNetworkInterfaceGetLocalizedDisplayName(i) as String? { d[n] = l }
    }
    return d
}

/// Those that are Wi-Fi, by BSD name.
func wifiInterfaces() -> Set<String> {
    Set((SCNetworkInterfaceCopyAll() as? [SCNetworkInterface] ?? []).filter { SCNetworkInterfaceGetInterfaceType($0) == kSCNetworkInterfaceTypeIEEE80211 }
        .compactMap { SCNetworkInterfaceGetBSDName($0) as String? })
}

/// The interface ETA's own sender uses (`eta status`), if ETA's command-line tool is installed.
func etaInterface() -> String? {
    for path in ["/usr/local/bin/eta", "/opt/homebrew/bin/eta"] where FileManager.default.isExecutableFile(atPath: path) {
        let p = Process(), pipe = Pipe()
        p.executableURL = URL(fileURLWithPath: path)
        p.arguments = ["status"]
        p.standardOutput = pipe
        p.standardError = FileHandle.nullDevice
        guard (try? p.run()) != nil else { continue }
        p.waitUntilExit()
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        if let j = try? JSONSerialization.jsonObject(with: data) as? [String: Any], let i = j["interface"] as? String, !i.isEmpty { return i }
    }
    return nil
}

// MARK: - Engine: baed's status, and BAE Player's settings sent to it

@MainActor
final class AudioEngine: ObservableObject {
    enum Paused: Equatable { case noService, noDriver }
    enum State: Equatable { case starting, idle, playing, paused(Paused) }

    @Published private(set) var state: State = .starting
    @Published private(set) var rate: Float64 = 0
    @Published private(set) var baeChosen = false
    @Published private(set) var cpuPercent = 0.0
    @Published private(set) var guardDB: Float = 0
    /// The sender, from baed's status (ETA's status-socket fields).
    @Published private(set) var sender: [String: Any] = [:]
    /// The sender's `peers`: the paired receiver(s) ("group") and receivers heard ("seen").
    @Published private(set) var peers: [String: Any] = [:]
    /// The two as ETA Player's panel (EtaPanel, built from eta/) reads them, and the interfaces to choose from.
    @Published var status: [String: Any] = [:]
    @Published private(set) var interfaces: [String: Any] = [:]
    /// Why the last command from the panel failed, for an alert.
    @Published var message: String?
    /// "auto" (baed picks: wired first, then where the receiver answers) or an interface name.
    @Published var iface: String = UserDefaults.standard.string(forKey: "iface") ?? "auto" {
        didSet { UserDefaults.standard.set(iface, forKey: "iface"); sendIface() }
    }
    /// Output rate: 0 the source's, 1 the DAC's highest, else a rate from the DAC's list.
    @Published var outTarget: Int = UserDefaults.standard.object(forKey: "outTarget") as? Int ?? 0 {
        didSet { UserDefaults.standard.set(outTarget, forKey: "outTarget"); sendOutTarget() }
    }
    /// Upsampling filter: 0 linear phase, 1 long linear phase, 2 minimum phase.
    @Published var filter: Int = UserDefaults.standard.object(forKey: "filter") as? Int ?? 0 {
        didSet { UserDefaults.standard.set(filter, forKey: "filter"); sendKind("filter", filter) }
    }
    /// Processing rate: the whole Tone chain at 1 (the output's rate), 2, 4, 8 or 16 times the source.
    @Published var processing: Int = UserDefaults.standard.object(forKey: "processing") as? Int ?? 1 {
        didSet { UserDefaults.standard.set(processing, forKey: "processing"); sendKind("proc", processing) }
    }
    @Published private(set) var stageRate: Float64 = 0
    /// DSD modulator: 0 standard (5th order), 1 precision (7th order).
    @Published var modulator: Int = UserDefaults.standard.object(forKey: "modulator") as? Int ?? 0 {
        didSet { UserDefaults.standard.set(modulator, forKey: "modulator"); sendKind("modulator", modulator) }
    }
    /// The rates the receiver's DAC takes (its ALSA device, through the receiver's CAPS).
    @Published private(set) var dacRates: [Int] = []
    /// How the DAC takes DSD64 to DSD1024: 0 not at all, 1 native, 2 DoP.
    @Published private(set) var dsdHow: [Int] = [0, 0, 0, 0, 0]
    /// What goes out now: kind 0 PCM, 1 native DSD, 2 DoP; outDSD 64 to 1024, or 0.
    @Published private(set) var outKind = 0
    @Published private(set) var outDSD = 0
    /// Convolution's response, as baed keeps it: the file's name ("" for none) and what it is.
    @Published private(set) var irName = ""
    @Published private(set) var irInfo = ""
    /// Why the last file couldn't be used.
    @Published private(set) var irError = ""
    @Published private(set) var activeIface = ""
    @Published private(set) var outRate: Float64 = 0

    /// Change settings by itself when the sound keeps dropping out.
    @Published var fixes: Bool = UserDefaults.standard.object(forKey: "fixDropouts") as? Bool ?? true {
        didSet { UserDefaults.standard.set(fixes, forKey: "fixDropouts")
            held = false
            if !fixes, making != nil { want = nil; making = nil }   // one on its way stops here
        }
    }
    /// What it changed by itself, until OK, Undo or another choice of the user's.
    @Published private(set) var changed: Changed?
    struct Setup: Equatable { var buffer: Int, cycle: Int, processing: Int, target: Int }
    struct Changed: Equatable { let advice: Advice, before: Setup, after: Setup }
    private var held = false   // undone, or the receiver didn't take it: from here it only asks, until BAE Player quits
    private var making: (advice: Advice, before: Setup)?   // a mode on its way that nobody pressed a button for
    /// What to change, shown with a button: when it isn't to be done by itself (Advice.swift).
    @Published private(set) var advice: Advice?
    private var advisor = Advisor(rough: Set(UserDefaults.standard.stringArray(forKey: "roughSettings") ?? []))
    private var want: Want?   // a mode from the advice, on its way to the receiver: EtaPanel does the same with its own

    private var conn = AudioEngine.connect()

    /// A connection to baed. One made while baed's job was unregistered (an update swaps its files)
    /// is invalid for good, so a failed status request makes a new one (tick).
    private static func connect() -> xpc_connection_t {
        let c = xpc_connection_create_mach_service("com.etaaudio.baed.app", nil, 0)
        xpc_connection_set_event_handler(c) { _ in }   // errors show up as failed status requests
        xpc_connection_resume(c)
        return c
    }
    private var settings: bae_settings?   // none until Model has read the saved ones: nothing goes to baed before
    /// Tone, as baed keeps it: BAE Player shows it and never switches it by itself.
    @Published private(set) var toneOn = true
    private var timers: [Timer] = []
    private var pushed = false   // settings, Tone and interface given to baed since it last (re)started

    init() {
        var a = addr(kAudioHardwarePropertyDefaultOutputDevice)
        AudioObjectAddPropertyListenerBlock(system, &a, DispatchQueue.main) { [weak self] _, _ in
            MainActor.assumeIsolated { self?.refreshChosen() }
        }
        timers.append(Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.tick() }
        })
        tick()
    }

    private func send(_ type: String, _ fill: (xpc_object_t) -> Void = { _ in }) {
        let m = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(m, "type", type)
        fill(m)
        // The answer isn't used, but baed up to 0.5.1 stops when it refuses a message that asked for none.
        xpc_connection_send_message_with_reply(conn, m, DispatchQueue.main) { _ in }
    }

    private func sendIface() { let i = iface; send("iface") { xpc_dictionary_set_string($0, "iface", i) } }
    private func sendKind(_ type: String, _ k: Int) { send(type) { xpc_dictionary_set_uint64($0, "kind", UInt64(k)) } }
    private func sendOutTarget() { let hz = UInt64(outTarget); send("out_rate") { xpc_dictionary_set_uint64($0, "hz", hz) } }

    /// New settings reach the running effects in baed at their next block (no rebuild), as in the VST.
    func apply(_ s: bae_settings) {
        settings = s
        var copy = s
        send("settings") { m in withUnsafeBytes(of: &copy) { xpc_dictionary_set_data(m, "settings", $0.baseAddress!, $0.count) } }
    }

    func setTone(_ on: Bool) {
        toneOn = on
        send("tone") { xpc_dictionary_set_bool($0, "on", on) }
    }

    /// EtaPanel's commands: ETA's status-socket words (docs/status-socket.md), as baed's messages.
    func run(_ cmd: String) {
        let w = cmd.split(separator: " ", maxSplits: 1).map(String.init), rest = w.count > 1 ? w[1] : ""
        switch w[0] {
        case "interface": iface = rest
        case "pair": ask("group", rest, cmd)   // BAE's sender picks its receiver with `group`
        case "group", "cycle", "dsd", "autoswitch", "unpair": ask(w[0], rest, cmd)
        case "sender": ask("sender_mode", rest, cmd)
        case "rx":     // rx buffer <ms>, rx usb <ms|auto>, rx output <id> ..., rx pair <id>
            let r = rest.split(separator: " ", maxSplits: 1).map(String.init)
            if r.count == 2 { ask("rx_" + r[0], r[1], cmd) }
        default: message = "\(cmd): BAE doesn't have this"
        }
    }

    /// One message with its answer: an error goes to `message`.
    private func ask(_ type: String, _ value: String, _ cmd: String) {
        ask(type, { xpc_dictionary_set_string($0, "value", value) }) { [weak self] err in if let err { self?.message = "\(cmd): \(err)" } }
    }

    /// A WAV for Convolution, or none. baed checks it, keeps it and says what's wrong; the one in use stays if it can't be used.
    func setIr(_ url: URL?) {
        irError = ""
        var data = Data()
        if let url {
            let size = (try? url.resourceValues(forKeys: [.fileSizeKey]))?.fileSize ?? 0
            guard size <= Int(BAE_IR_MAX_BYTES) else { irError = "That file is over 16 MB. Use a shorter response."; return }
            guard let d = try? Data(contentsOf: url), !d.isEmpty else { irError = "Couldn't read that file."; return }
            data = d
        }
        ask("ir", { m in
            guard let url else { return }
            xpc_dictionary_set_string(m, "name", url.lastPathComponent)
            data.withUnsafeBytes { xpc_dictionary_set_data(m, "wav", $0.baseAddress!, $0.count) }
        }) { [weak self] err in self?.irError = err ?? ""; self?.tick() }
    }

    private func ask(_ type: String, _ fill: (xpc_object_t) -> Void, _ done: @escaping @MainActor (String?) -> Void) {
        let m = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(m, "type", type)
        fill(m)
        xpc_connection_send_message_with_reply(conn, m, DispatchQueue.main) { r in
            let err = xpc_get_type(r) != XPC_TYPE_DICTIONARY ? "BAE's background service isn't answering"
                : xpc_dictionary_get_string(r, "error").map { String(cString: $0) }
                    .map { $0 == "unknown request" ? "BAE's background service is older than BAE Player and doesn't know this setting. Update it with the button at the top, or restart the Mac if there is none." : $0 }
            MainActor.assumeIsolated { done(err) }
        }
    }

    /// `sender` and `peers` for the panel, and the interfaces in etad's shape.
    private func forPanel() {
        if case .paused(.noService) = state { status = ["ok": false, "error": "BAE's background service isn't running"] } else {
            status = sender
            status["ahead"] = nil   // BAE has no file player: nil hides the panel's Stored mode
            status["album_queue"] = nil   // and its Album Queue switch
            if outDSD > 0 { status["player"] = ["dsd_rate": outDSD * 44_100] }   // the card says DSD256, not the rate of its packets
        }
        // the sender gives the paired receiver by address; the panel and `group` go by DEVICE_ID, which "group" has
        if var pd = peers["paired"] as? [String: Any], let id = (peers["group"] as? [[String: Any]])?.first?["id"] { pd["id"] = id; peers["paired"] = pd }
        let up = linkLocalInterfaces(), labels = interfaceLabels(), wifi = wifiInterfaces()
        interfaces = ["mode": iface, "interfaces": Array(Set(up + [iface]).subtracting(["auto"])).sorted().map {
            ["name": $0, "label": labels[$0] ?? $0, "link": up.contains($0), "kind": wifi.contains($0) ? "wifi" : "ethernet"] as [String: Any]
        }]
    }

    private var onWifi: Bool {
        (interfaces["interfaces"] as? [[String: Any]] ?? []).contains { $0["name"] as? String == sender["interface"] as? String && $0["kind"] as? String == "wifi" }
    }

    /// This second's counters, to the advisor.
    private func advise() {
        func n(_ d: [String: Any], _ k: String) -> Int { (d[k] as? NSNumber)?.intValue ?? 0 }
        let rx = sender["rx"] as? [String: Any] ?? [:]
        let from = sender["group"] as? [[String: Any]] ?? [rx]   // several receivers: any of them
        var now = Advisor.Now()
        now.receiver = sender["receiver"] as? String ?? ""
        now.iface = sender["interface"] as? String ?? ""
        now.wifi = onWifi
        now.buffer = us("buffer_ms", 0); now.min = us("buffer_min_ms", 10); now.cycle = n(sender, "cycle_setting_us")
        now.target = outTarget; now.dsd = outDSD; now.dsdHow = dsdHow
        now.rate = rate; now.sent = stageRate; now.processing = processing
        now.stream = n(sender, "generation")
        now.playing = state == .playing && rx["output_running"] as? Bool == true
        now.gaps = from.reduce(0) { $0 + n($1, "gaps") }
        now.dry = from.reduce(0) { $0 + n($1, "underruns") }
        now.late = n(sender, "late_cycles")
        pursue()
        advisor.see(now, at: ProcessInfo.processInfo.systemUptime)
        if let c = changed, setup != c.after { changed = nil }   // the user chose something else since
        if fixes, !held, want == nil, let a = advisor.advice, !a.asks { make(a, alone: true) }
        showAdvice()
    }

    private func us(_ k: String, _ none: Double) -> Int { Int((((sender[k] as? NSNumber)?.doubleValue ?? none) * 1000).rounded()) }
    private var setup: Setup { Setup(buffer: us("buffer_ms", 0), cycle: (sender["cycle_setting_us"] as? NSNumber)?.intValue ?? 0, processing: processing, target: outTarget) }

    /// The next command of a mode on its way, and whether it got there.
    private func pursue() {
        guard var w = want else { return }
        let now = setup
        if !w.done(now.buffer, now.cycle, nil) {
            if let cmd = w.next(now.buffer, now.cycle) { run(cmd) }
            want = w
            return
        }
        want = nil
        guard let m = making else { return }
        making = nil
        if now.buffer == w.buffer && now.cycle == w.cycle { changed = Changed(advice: m.advice, before: m.before, after: now) } else { held = true }
    }

    private func make(_ a: Advice, alone: Bool) {
        let before = setup
        changed = nil
        making = nil
        switch a.fix {
        case .mode(let m):
            let min = us("buffer_min_ms", 10)
            want = Want(buffer: m.buffer(min: min, wifi: onWifi), cycle: m.cycle(wifi: onWifi), until: ProcessInfo.processInfo.systemUptime + 8)
            if alone { making = (a, before) }
            pursue()
        case .processing(let x): processing = x
        case .output(let x): outTarget = x
        }
        if alone, want == nil { changed = Changed(advice: a, before: before, after: setup) }
        advisor.forget()
    }

    private func showAdvice() {
        if advice != advisor.advice { advice = advisor.advice }
        let r = advisor.rough.sorted()
        if r != UserDefaults.standard.stringArray(forKey: "roughSettings") ?? [] { UserDefaults.standard.set(r, forKey: "roughSettings") }
    }

    func takeAdvice() { if let a = advice { make(a, alone: false); showAdvice() } }
    func refuseAdvice() { advisor.refuse(); showAdvice() }
    func keepChange() { changed = nil }
    func undoChange() {
        guard let c = changed else { return }
        held = true
        changed = nil
        if processing != c.before.processing { processing = c.before.processing }
        if outTarget != c.before.target { outTarget = c.before.target }
        if c.before.buffer != c.after.buffer || c.before.cycle != c.after.cycle {
            want = Want(buffer: c.before.buffer, cycle: c.before.cycle, until: ProcessInfo.processInfo.systemUptime + 8)
            pursue()
        }
    }

    private func tick() {
        refreshChosen()
        let m = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(m, "type", "status")
        let r = xpc_connection_send_message_with_reply_sync(conn, m)
        guard xpc_get_type(r) == XPC_TYPE_DICTIONARY, let c = xpc_dictionary_get_string(r, "json"),
              let j = try? JSONSerialization.jsonObject(with: Data(String(cString: c).utf8)) as? [String: Any] else {
            state = .paused(.noService)
            xpc_connection_cancel(conn)
            conn = Self.connect()   // try afresh next second
            pushed = false   // baed comes back with what it saved; BAE Player's may be newer
            forPanel()
            return
        }
        if let t = j["tone"] as? Bool, t != toneOn { toneOn = t }
        if !pushed, let settings { pushed = true; apply(settings); sendIface(); sendOutTarget(); sendKind("filter", filter); sendKind("modulator", modulator); sendKind("proc", processing) }
        irName = j["ir"] as? String ?? ""
        irInfo = j["ir_info"] as? String ?? ""
        activeIface = j["active_iface"] as? String ?? ""
        outRate = (j["out_rate"] as? NSNumber)?.doubleValue ?? 0
        stageRate = (j["stage_rate"] as? NSNumber)?.doubleValue ?? 0
        dacRates = (j["dac_rates"] as? [NSNumber])?.map(\.intValue) ?? []
        dsdHow = (j["dsd"] as? [NSNumber])?.map(\.intValue) ?? [0, 0, 0, 0, 0]
        outKind = (j["out_kind"] as? NSNumber)?.intValue ?? 0
        outDSD = (j["out_dsd"] as? NSNumber)?.intValue ?? 0
        rate = (j["rate"] as? NSNumber)?.doubleValue ?? 0
        cpuPercent = (j["cpu"] as? NSNumber)?.doubleValue ?? 0
        guardDB = (j["guard_db"] as? NSNumber)?.floatValue ?? 0
        sender = j["sender"] as? [String: Any] ?? [:]
        peers = j["peers"] as? [String: Any] ?? [:]
        defer { forPanel(); advise() }
        if j["attached"] as? Bool != true { state = .paused(.noDriver); return }
        state = j["running"] as? Bool == true && sender["state"] as? String == "STREAMING" ? .playing : .idle
    }

    private func refreshChosen() {
        let d = defaultOutput()
        baeChosen = d != 0 && getString(d, kAudioDevicePropertyDeviceUID) == baeUID
    }

    func chooseETA() { if let e = device(etaUID) { setDefaultOutput(e) } }
    func chooseBAE() { if let b = device(baeUID) { setDefaultOutput(b) } }

    /// baed keeps running when BAE Player quits, as etad does when ETA Player quits.
    func shutDown() {}
}

/// What EtaPanel (ETA Player's settings, build/EtaPanel.swift) talks to: baed here, etad in ETA Player.
typealias Player = AudioEngine
