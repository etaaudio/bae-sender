// BAE Player's Core Audio setup: tap the BAE device, run the DSP (io.c), play into ETA.
// SPDX-License-Identifier: MPL-2.0
// Design: docs/designs/eta-bae.md, "Audio setup", "Running only while something plays to BAE",
// "Sample rate". Everything here runs on the main queue; only bae_io_proc runs on the audio thread.
import AppKit
import CoreAudio
import Foundation

let etaUID = "com.etaaudio.device"
let baeUID = "com.etaaudio.bae.device"
private let system = AudioObjectID(kAudioObjectSystemObject)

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

@discardableResult
func setNominalRate(_ d: AudioObjectID, _ rate: Float64) -> OSStatus {
    var a = addr(kAudioDevicePropertyNominalSampleRate), r = rate
    return AudioObjectSetPropertyData(d, &a, 0, nil, UInt32(MemoryLayout<Float64>.size), &r)
}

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

// MARK: - Engine

@MainActor
final class AudioEngine: ObservableObject {
    enum Paused: Equatable { case noDriver, noETA, noPermission, exclusive, unsupportedFormat, error(String) }
    enum State: Equatable { case starting, idle, playing, paused(Paused) }

    @Published private(set) var state: State = .starting
    @Published private(set) var rate: Float64 = 0
    @Published private(set) var etaName = "ETA"
    @Published private(set) var baeChosen = false
    @Published private(set) var cpuPercent = 0.0
    @Published private(set) var guardDB: Float = 0

    private var settings = bae_settings()
    private var toneOn = true
    private var io: OpaquePointer?
    private var tap = AudioObjectID(kAudioObjectUnknown)
    private var agg = AudioObjectID(kAudioObjectUnknown)
    private var procID: AudioDeviceIOProcID?
    private var bae = AudioObjectID(0), eta = AudioObjectID(0)
    private var running = false
    private var lastPlaying = Date.distantPast, zeroSince: Date?
    private let me = processObject(pid: getpid())
    private var timers: [Timer] = []
    private var pendingRebuild: DispatchWorkItem?
    private var listening: [(AudioObjectID, AudioObjectPropertyAddress, AudioObjectPropertyListenerBlock)] = []

    init() {
        bae_settings_default(&settings)
        watch(system, kAudioHardwarePropertyDevices) { [weak self] in self?.rebuildSoon() }
        watch(system, kAudioHardwarePropertyDefaultOutputDevice) { [weak self] in self?.refreshChosen() }
        timers.append(Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.freeRetired() }
        })
        timers.append(Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.tick() }
        })
        start()
    }

    // MARK: Settings

    /// New settings reach the running DSP at the next audio callback (no rebuild), as in the VST.
    func apply(_ s: bae_settings) {
        let osChanged = s.os != settings.os
        settings = s
        guard let io else { return }
        var copy = s
        bae_io_set_settings(io, &copy)
        if osChanged { publishBuild() }   // a new oversampling factor resets the oversamplers: crossfade to a fresh build instead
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

    // MARK: Setup and teardown

    private func start() {
        teardown()
        refreshChosen()
        guard let b = device(baeUID) else { state = .paused(.noDriver); return }
        guard let e = device(etaUID) else { state = .paused(.noETA); return }
        bae = b; eta = e
        etaName = getString(e, kAudioObjectPropertyName) ?? "ETA"
        if let owner: pid_t = get(e, kAudioDevicePropertyHogMode, pid_t(-1)), owner != -1, owner != getpid() {
            state = .paused(.exclusive); watchDevices(); return
        }
        rate = nominalRate(b)
        if nominalRate(e) != rate { setNominalRate(e, rate) }

        // A device tap of everything played to BAE, except us. Nothing is muted: BAE discards its audio.
        let desc = CATapDescription(excludingProcesses: [me], deviceUID: baeUID, stream: 0)
        desc.name = "BAE Player"
        desc.isPrivate = true
        desc.muteBehavior = .unmuted
        let status = AudioHardwareCreateProcessTap(desc, &tap)
        guard status == noErr else { state = .paused(.noPermission); tap = AudioObjectID(kAudioObjectUnknown); return }
        let tapUID = getString(tap, kAudioTapPropertyUID) ?? desc.uuid.uuidString
        if let f = get(tap, kAudioTapPropertyFormat, AudioStreamBasicDescription()),
           f.mChannelsPerFrame != 2 || f.mFormatFlags & kAudioFormatFlagIsFloat == 0 || f.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0 {
            state = .paused(.unsupportedFormat); teardown(); return
        }

        let aggDesc: [String: Any] = [
            kAudioAggregateDeviceUIDKey: "com.etaaudio.bae.aggregate.\(UUID().uuidString)",
            kAudioAggregateDeviceNameKey: "BAE Player",
            kAudioAggregateDeviceIsPrivateKey: true,
            kAudioAggregateDeviceMainSubDeviceKey: etaUID,
            kAudioAggregateDeviceClockDeviceKey: etaUID,
            kAudioAggregateDeviceSubDeviceListKey: [[kAudioSubDeviceUIDKey: etaUID]],
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: tapUID, kAudioSubTapDriftCompensationKey: true]],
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

    func shutDown() { teardown() }

    private func rebuildSoon() {
        pendingRebuild?.cancel()
        let work = DispatchWorkItem { [weak self] in MainActor.assumeIsolated { self?.start() } }
        pendingRebuild = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5, execute: work)
    }

    // MARK: Running only while something plays to BAE

    private func tick() {
        refreshChosen()
        guard let procID, let io else { return }
        let apps = playing(to: bae, except: me)
        if !apps.isEmpty {
            lastPlaying = Date()
            if !running, AudioDeviceStart(agg, procID) == noErr { running = true }
        } else if running && Date().timeIntervalSince(lastPlaying) >= 3 {
            AudioDeviceStop(agg, procID)
            running = false
        }
        var st = bae_io_stats()
        bae_io_read_stats(io, &st, 1)
        cpuPercent = st.period_ns > 0 ? st.avg_ns / st.period_ns * 100 : 0
        guardDB = st.guard_db_max
        // A denied permission can deliver zeros instead of failing (design Q1(8)).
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

    func retry() { start() }

    // MARK: Listeners

    private func watch(_ obj: AudioObjectID, _ sel: AudioObjectPropertySelector, _ action: @escaping @MainActor () -> Void) {
        var a = addr(sel)
        let block: AudioObjectPropertyListenerBlock = { _, _ in MainActor.assumeIsolated { action() } }
        if AudioObjectAddPropertyListenerBlock(obj, &a, DispatchQueue.main, block) == noErr { listening.append((obj, a, block)) }
    }

    private var deviceWatchStart = 0
    private func watchDevices() {
        deviceWatchStart = listening.count
        watch(bae, kAudioDevicePropertyNominalSampleRate) { [weak self] in self?.baeRateChanged() }
        watch(eta, kAudioDevicePropertyHogMode) { [weak self] in self?.hogChanged() }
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

    private func baeRateChanged() {
        let r = nominalRate(bae)
        guard r > 0, r != rate else { return }
        rate = r
        setNominalRate(eta, r)           // ETA follows BAE, as any app playing to ETA may
        if let io { bae_io_set_rate(io, UInt32(r)) }
        publishBuild()
    }

    private func hogChanged() {
        let owner: pid_t = get(eta, kAudioDevicePropertyHogMode, pid_t(-1)) ?? -1
        if owner != -1 && owner != getpid() { teardown(); state = .paused(.exclusive); watchDevices() }
        else if case .paused(.exclusive) = state { start() }
    }

    var oversampling: Int { rate > 0 ? 1 << Int(bae_os_for_rate(UInt32(rate))) : 1 }
}
