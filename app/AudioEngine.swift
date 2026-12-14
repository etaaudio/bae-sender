// BAE Player's engine: tap the BAE device, run the DSP (io.c), and send the result to the receiver
// as BAE's own ETA sender (sender/). SPDX-License-Identifier: MPL-2.0
// Design: docs/designs/eta-bae.md, revision 5. Everything here runs on the main queue; bae_io_proc
// runs on Core Audio's thread and the sender on its own.
import AppKit
import CoreAudio
import Foundation

let etaUID = "com.etaaudio.device"
let baeUID = "com.etaaudio.bae.device"
private let system = AudioObjectID(kAudioObjectSystemObject)
private let kPropPPB: AudioObjectPropertySelector = 0x6270_7062   // 'bppb': the BAE device's clock offset, ppb

// MARK: - Core Audio property helpers

func addr(_ sel: AudioObjectPropertySelector, _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress(mSelector: sel, mScope: scope, mElement: kAudioObjectPropertyElementMain)
}

func get<T>(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ initial: T, scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> T? {
    var a = addr(sel, scope), v = initial, size = UInt32(MemoryLayout<T>.size)
    return AudioObjectGetPropertyData(obj, &a, 0, nil, &size, &v) == noErr ? v : nil
}

func getIDs(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> [AudioObjectID] {
    var a = addr(sel, scope), size: UInt32 = 0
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

func nominalRate(_ d: AudioObjectID) -> Float64 { get(d, kAudioDevicePropertyNominalSampleRate, Float64(0)) ?? 0 }

func defaultOutput() -> AudioObjectID { get(system, kAudioHardwarePropertyDefaultOutputDevice, AudioObjectID(0)) ?? 0 }

@discardableResult
func setDefaultOutput(_ d: AudioObjectID) -> OSStatus {
    var a = addr(kAudioHardwarePropertyDefaultOutputDevice), v = d
    return AudioObjectSetPropertyData(system, &a, 0, nil, UInt32(MemoryLayout<AudioObjectID>.size), &v)
}

private func processObject(pid: pid_t) -> AudioObjectID {
    var a = addr(kAudioHardwarePropertyTranslatePIDToProcessObject), p = pid
    var obj = AudioObjectID(kAudioObjectUnknown), size = UInt32(MemoryLayout<AudioObjectID>.size)
    AudioObjectGetPropertyData(system, &a, UInt32(MemoryLayout<pid_t>.size), &p, &size, &obj)
    return obj
}

/// Processes other than us that are producing output to `dev`.
private func playing(to dev: AudioObjectID, except me: AudioObjectID) -> [AudioObjectID] {
    getIDs(system, kAudioHardwarePropertyProcessObjectList).filter { p in
        p != me
            && (get(p, kAudioProcessPropertyIsRunningOutput, UInt32(0)) ?? 0) != 0
            && getIDs(p, kAudioProcessPropertyDevices, scope: kAudioObjectPropertyScopeOutput).contains(dev)
    }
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

// MARK: - Engine

@MainActor
final class AudioEngine: ObservableObject {
    enum Paused: Equatable { case noDriver, noPermission, unsupportedFormat, error(String) }
    enum State: Equatable { case starting, idle, playing, paused(Paused) }

    @Published private(set) var state: State = .starting
    @Published private(set) var rate: Float64 = 0
    @Published private(set) var baeChosen = false
    @Published private(set) var cpuPercent = 0.0
    @Published private(set) var guardDB: Float = 0
    /// The sender, from its status (ETA's status-socket fields).
    @Published private(set) var sender: [String: Any] = [:]
    @Published var iface: String = UserDefaults.standard.string(forKey: "iface") ?? "" {
        didSet { UserDefaults.standard.set(iface, forKey: "iface"); restartSender() }
    }

    private var settings = bae_settings()
    private var toneOn = true
    private var io: OpaquePointer?
    private var tap = AudioObjectID(kAudioObjectUnknown)
    private var agg = AudioObjectID(kAudioObjectUnknown)
    private var procID: AudioDeviceIOProcID?
    private var bae = AudioObjectID(0)
    private var running = false
    private var lastPlaying = Date.distantPast, zeroSince: Date?
    private let me = processObject(pid: getpid())
    private var timers: [Timer] = []
    private var pendingRebuild: DispatchWorkItem?
    private var listening: [(AudioObjectID, AudioObjectPropertyAddress, AudioObjectPropertyListenerBlock)] = []
    private var deviceWatchStart = 0

    init() {
        bae_settings_default(&settings)
        if iface.isEmpty { iface = etaInterface() ?? linkLocalInterfaces().first ?? "en0" }
        watch(system, kAudioHardwarePropertyDevices) { [weak self] in self?.rebuildSoon() }
        watch(system, kAudioHardwarePropertyDefaultOutputDevice) { [weak self] in self?.refreshChosen() }
        timers.append(Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.pumpClock() }
        })
        timers.append(Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.freeRetired() }
        })
        timers.append(Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.tick() }
        })
        start()
        restartSender()
    }

    // MARK: Settings

    /// New settings reach the running DSP at the next audio callback (no rebuild), as in the VST.
    func apply(_ s: bae_settings) {
        let osChanged = s.os != settings.os
        settings = s
        guard let io else { return }
        var copy = s
        bae_io_set_settings(io, &copy)
        if osChanged { publishBuild() }
    }

    func setTone(_ on: Bool) {
        toneOn = on
        if let io { bae_io_set_on(io, on ? 1 : 0) }
    }

    private func publishBuild() {
        guard let io, rate > 0 else { return }
        var s = settings
        guard let b = bae_build_new(Float(rate), &s) else { return }
        if let old = bae_io_publish(io, b) { bae_build_free(old) }
    }

    private func freeRetired() {
        guard let io else { return }
        while let b = bae_io_take_retired(io) { bae_build_free(b) }
    }

    // MARK: The sender

    private func restartSender() {
        bae_sender_stop()
        guard !iface.isEmpty else { return }
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("BAE Player")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        _ = bae_sender_start(iface, dir.appendingPathComponent("device_id").path)
    }

    /// The sender's clock offset (the DAC's, against this Mac) goes to the BAE device, so apps play at the DAC's pace.
    private func pumpClock() {
        var ppb: Int64 = 0
        guard bae != 0, bae_src_take_ppb(&ppb) != 0 else { return }
        var a = addr(kPropPPB)
        var n: CFNumber = CFNumberCreate(nil, .sInt64Type, &ppb)
        AudioObjectSetPropertyData(bae, &a, 0, nil, UInt32(MemoryLayout<CFNumber>.size), &n)
    }

    func unpairSender() { bae_sender_unpair() }

    // MARK: Setup and teardown

    private func start() {
        teardown()
        refreshChosen()
        guard let b = device(baeUID) else { state = .paused(.noDriver); bae_src_set_device(0, 0); return }
        bae = b
        rate = nominalRate(b)

        // A device tap of everything played to BAE, except us. Nothing is muted: BAE discards its audio.
        let desc = CATapDescription(excludingProcesses: [me], deviceUID: baeUID, stream: 0)
        desc.name = "BAE Player"
        desc.isPrivate = true
        desc.muteBehavior = .unmuted
        guard AudioHardwareCreateProcessTap(desc, &tap) == noErr else { state = .paused(.noPermission); tap = AudioObjectID(kAudioObjectUnknown); return }
        let tapUID = getString(tap, kAudioTapPropertyUID) ?? desc.uuid.uuidString
        if let f = get(tap, kAudioTapPropertyFormat, AudioStreamBasicDescription()),
           f.mChannelsPerFrame != 2 || f.mFormatFlags & kAudioFormatFlagIsFloat == 0 || f.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0 {
            state = .paused(.unsupportedFormat); teardown(); return
        }
        // On BAE's own clock: the tap and the device agree, so nothing is resampled.
        let aggDesc: [String: Any] = [
            kAudioAggregateDeviceUIDKey: "com.etaaudio.bae.aggregate.\(UUID().uuidString)",
            kAudioAggregateDeviceNameKey: "BAE Player",
            kAudioAggregateDeviceIsPrivateKey: true,
            kAudioAggregateDeviceMainSubDeviceKey: baeUID,
            kAudioAggregateDeviceClockDeviceKey: baeUID,
            kAudioAggregateDeviceSubDeviceListKey: [[kAudioSubDeviceUIDKey: baeUID]],
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: tapUID, kAudioSubTapDriftCompensationKey: false]],
            kAudioAggregateDeviceTapAutoStartKey: false,
        ]
        guard AudioHardwareCreateAggregateDevice(aggDesc as CFDictionary, &agg) == noErr else {
            state = .paused(.error("couldn't create the aggregate device")); teardown(); return
        }
        var frames: UInt32 = 256, bufAddr = addr(kAudioDevicePropertyBufferFrameSize)
        AudioObjectSetPropertyData(agg, &bufAddr, 0, nil, UInt32(MemoryLayout<UInt32>.size), &frames)
        let maxFrames = get(agg, kAudioDevicePropertyBufferFrameSizeRange, AudioValueRange(mMinimum: 0, mMaximum: 4096))?.mMaximum ?? 4096

        io = bae_io_create(UInt32(min(max(maxFrames, 512), 16384)))
        guard let io else { state = .paused(.error("out of memory")); teardown(); return }
        bae_io_set_ring(io, 1)
        bae_io_set_rate(io, UInt32(rate))
        bae_io_set_on(io, toneOn ? 1 : 0)
        publishBuild()
        guard AudioDeviceCreateIOProcID(agg, bae_io_proc_ptr(), UnsafeMutableRawPointer(io), &procID) == noErr else {
            state = .paused(.error("couldn't start audio")); teardown(); return
        }
        watchDevices()
        state = .idle
        tick()
    }

    private func teardown() {
        if let procID {
            if running, let io {
                bae_io_set_on(io, 0)
                for _ in 0..<20 where bae_io_faded_out(io) == 0 { usleep(5000) }   // up to 100 ms for the fade
                bae_io_set_on(io, toneOn ? 1 : 0)
            }
            AudioDeviceStop(agg, procID)
            AudioDeviceDestroyIOProcID(agg, procID)
        }
        procID = nil
        running = false
        if agg != kAudioObjectUnknown { AudioHardwareDestroyAggregateDevice(agg) }
        if tap != kAudioObjectUnknown { AudioHardwareDestroyProcessTap(tap) }
        agg = AudioObjectID(kAudioObjectUnknown)
        tap = AudioObjectID(kAudioObjectUnknown)
        if let io { bae_io_destroy(io) }
        io = nil
        unwatchDevices()
    }

    func shutDown() {
        bae_sender_stop()   // CLOSE to the receiver: it can go straight back to the Mac's ETA
        teardown()
    }

    private func rebuildSoon() {
        pendingRebuild?.cancel()
        let work = DispatchWorkItem { [weak self] in MainActor.assumeIsolated { self?.start() } }
        pendingRebuild = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5, execute: work)
    }

    // MARK: Running only while something plays to BAE

    private func tick() {
        refreshChosen()
        var buf = [CChar](repeating: 0, count: 4096)
        if bae_sender_status(&buf, buf.count) > 0,
           let j = try? JSONSerialization.jsonObject(with: Data(String(cString: buf).utf8)) as? [String: Any] { sender = j }
        guard let procID, let io else { bae_src_set_device(0, 0); return }
        let apps = playing(to: bae, except: me)
        if !apps.isEmpty {
            lastPlaying = Date()
            if !running, AudioDeviceStart(agg, procID) == noErr { running = true }
        } else if running && Date().timeIntervalSince(lastPlaying) >= 3 {
            AudioDeviceStop(agg, procID)
            running = false
        }
        bae_src_set_device(UInt32(rate), running && !apps.isEmpty ? 1 : 0)
        var st = bae_io_stats()
        bae_io_read_stats(io, &st, 1)
        cpuPercent = st.period_ns > 0 ? st.avg_ns / st.period_ns * 100 : 0
        guardDB = st.guard_db_max
        // A denied permission can deliver zeros instead of failing.
        if running && !apps.isEmpty && st.in_peak == 0 {
            zeroSince = zeroSince ?? Date()
            if Date().timeIntervalSince(zeroSince!) >= 3 { teardown(); state = .paused(.noPermission); return }
        } else { zeroSince = nil }
        state = running ? .playing : .idle
    }

    private func refreshChosen() {
        let d = defaultOutput()
        baeChosen = d != 0 && getString(d, kAudioDevicePropertyDeviceUID) == baeUID
    }

    func chooseETA() { if let e = device(etaUID) { setDefaultOutput(e) } }
    func chooseBAE() { if let b = device(baeUID) { setDefaultOutput(b) } }

    // MARK: Listeners

    private func watch(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ action: @escaping @MainActor () -> Void) {
        var a = addr(sel)
        let block: AudioObjectPropertyListenerBlock = { _, _ in MainActor.assumeIsolated { action() } }
        if AudioObjectAddPropertyListenerBlock(obj, &a, DispatchQueue.main, block) == noErr { listening.append((obj, a, block)) }
    }

    private func watchDevices() {
        deviceWatchStart = listening.count
        watch(bae, kAudioDevicePropertyNominalSampleRate) { [weak self] in self?.baeRateChanged() }
    }

    private func unwatchDevices() {
        guard deviceWatchStart > 0, deviceWatchStart <= listening.count else { return }
        for (obj, a, block) in listening[deviceWatchStart...] {
            var a = a
            AudioObjectRemovePropertyListenerBlock(obj, &a, DispatchQueue.main, block)
        }
        listening.removeSubrange(deviceWatchStart...)
        deviceWatchStart = 0
    }

    /// An app changed BAE's rate: the DSP rebuilds for it, and the sender re-opens the stream at it.
    private func baeRateChanged() {
        let r = nominalRate(bae)
        guard r > 0, r != rate else { return }
        rate = r
        if let io { bae_io_set_rate(io, UInt32(r)) }
        publishBuild()
        bae_src_set_device(UInt32(r), running ? 1 : 0)
    }

    var oversampling: Int { rate > 0 ? 1 << Int(bae_os_for_rate(UInt32(rate))) : 1 }
}
