// What to change when the sound keeps dropping out: worked out from the counters the receiver and baed's sender report
// every second. AudioEngine does it by itself and says so, or shows it with a button. SPDX-License-Identifier: MPL-2.0
// PlayMode is ETA's (eta-sender/mac/App/EtaPanel.swift). tests/advice_test.swift
import Foundation

struct Advice: Equatable {
    enum Fix: Equatable { case mode(PlayMode), processing(Int), output(Int) }   // output: as AudioEngine.outTarget
    var fix: Fix
    var title: String, text: String, button: String
    var done = ""        // the title once it's done
    var trouble = true   // false: it plays well, and could play sooner
    var asks = false     // only with the button: it could get louder, or nothing is wrong
}

struct Advisor {
    /// One second of status.
    struct Now {
        var receiver = "", iface = "", wifi = false
        var buffer = 0, cycle = 0, min = 0          // us
        var target = 0, dsd = 0, dsdHow = [Int]()   // the output rate chosen, the DSD sent (0: PCM), how the DAC takes DSD64 to 1024
        var rate = 0.0, sent = 0.0                  // Hz: the music's, and what it's sent at
        var processing = 1
        var stream = 0, playing = false             // the counters start again with each stream
        var gaps = 0, dry = 0, late = 0             // packets lost, the receiver ran out, the Mac sent too late
    }

    static let window = 120.0, enough = 3   // this many dropouts (seconds that had any) in 2 minutes: one alone is chance
    static let calm = 600.0                 // played this long without one: the advice is out of date
    static let steady = 1800.0              // this long without one: a shorter delay is worth trying

    private(set) var advice: Advice?
    /// Settings that dropped out, or that the user didn't want back: never offered as a shorter delay. Kept by the app.
    private(set) var rough: Set<String>
    private var refused: [Advice.Fix] = []    // "Not Now", until BAE Player quits
    private var key = "", stream = 0, since = 0.0, last: Now?, lastAt = 0.0, lateBefore = false
    private var bad: [(at: Double, mac: Bool)] = [], clean = 0.0
    private var offered = ""   // the settings `sooner` would bring

    init(rough: Set<String> = []) { self.rough = rough }

    private static func place(_ n: Now, _ buffer: Int, _ cycle: Int) -> String { "\(n.receiver)|\(n.iface)|\(buffer)|\(cycle)" }

    mutating func see(_ n: Now, at t: Double) {
        let k = "\(Self.place(n, n.buffer, n.cycle))|\(n.target)|\(n.processing)"
        if k != key { key = k; last = nil; forget() }   // other settings: what was counted says nothing about them
        guard n.playing else { last = nil; return }
        guard let was = last, n.stream == stream, n.gaps >= was.gaps, n.dry >= was.dry, n.late >= was.late else {
            stream = n.stream; since = t; last = n; lastAt = t; lateBefore = false
            return
        }
        let lost = n.gaps > was.gaps, dry = n.dry > was.dry, late = n.late > was.late, dt = Swift.min(t - lastAt, 5)
        last = n; lastAt = t
        defer { lateBefore = late }
        if t - since < 3 { return }   // the start of a stream doesn't count
        bad.removeAll { t - $0.at > Self.window }
        if lost || dry {
            clean = 0
            // nothing was lost on the way, and the Mac was late just then: it wasn't the network
            bad.append((t, dry && !lost && (late || lateBefore)))
            if advice?.trouble == false { advice = nil }
            if bad.count >= Self.enough {
                rough.insert(Self.place(n, n.buffer, n.cycle))
                advice = help(n)
            }
            return
        }
        clean += dt
        if advice?.trouble == true, clean >= Self.calm { advice = nil }
        if advice == nil, clean >= Self.steady { advice = sooner(n) }
    }

    /// "Not Now"
    mutating func refuse() {
        if let a = advice {
            refused.append(a.fix)
            if !a.trouble { rough.insert(offered) }
        }
        forget()
    }
    mutating func forget() { advice = nil; bad = []; clean = 0 }

    /// The first of these that isn't refused. What leaves the sound alone comes before a lower rate.
    private func help(_ n: Now) -> Advice? {
        let often = "\(bad.count) dropouts in the last 2 minutes."
        let processing: Advice? = n.processing <= 1 ? nil : Advice(
            fix: .processing(n.processing / 2), title: "This Mac is falling behind",
            text: "\(often) The sound left the Mac too late. A lower processing rate gives it less to do.",
            button: n.processing / 2 == 1 ? "Process at the Output Rate" : "Process at \(n.processing / 2)×",
            done: "BAE lowered the processing rate")
        let modes = [PlayMode.everyday, .smooth].filter { m in   // only towards a bigger buffer, or fewer sends for the same one
            let b = m.buffer(min: n.min, wifi: n.wifi)
            return b > n.buffer || (b == n.buffer && m.cycle(wifi: n.wifi) > n.cycle)
        }.map { m in
            Advice(fix: .mode(m), title: "The sound keeps dropping out",
                   text: "\(often) \(m.name) keeps \(m.buffer(min: n.min, wifi: n.wifi) / 1000) ms of sound in the receiver instead of \(Self.ms(n.buffer)), to play on through short breaks in the network."
                       + (m == .smooth ? " The sound starts half a second later, so it doesn't suit video." : ""),
                   button: "Use \(m.name)", done: "BAE switched to \(m.name)")
        }
        let mac = 3 * bad.filter(\.mac).count >= 2 * bad.count
        let all = (mac ? [processing].compactMap { $0 } : []) + modes + [lower(n, often)].compactMap { $0 }
        return all.first { !refused.contains($0.fix) }
    }

    /// Less to send: the next lower DSD the DAC takes, else the music's own rate.
    private func lower(_ n: Now, _ often: String) -> Advice? {
        let to: Int
        if n.dsd > 0 { to = n.dsdHow.indices.map { 64 << $0 }.last { $0 < n.dsd && n.dsdHow[$0.trailingZeroBitCount - 6] != 0 } ?? 0 }
        else if n.target != 0, n.rate > 0, n.sent > n.rate { to = 0 }
        else { return nil }
        return Advice(fix: .output(to), title: "The sound keeps dropping out",
                      text: "\(often) A lower output rate sends less over the network."
                          + (n.dsd > 0 && to == 0 ? " PCM can play louder than DSD: turn your amp down first." : ""),
                      button: to == 0 ? "Send at the Music's Rate" : "Send DSD\(to)",
                      done: to == 0 ? "BAE now sends at the music's rate" : "BAE now sends DSD\(to)", asks: n.dsd > 0 && to == 0)
    }

    /// Long without a dropout, over a cable, with a big buffer: Everyday plays with less delay.
    private mutating func sooner(_ n: Now) -> Advice? {
        let m = PlayMode.everyday, b = m.buffer(min: n.min, wifi: n.wifi)
        offered = Self.place(n, b, m.cycle(wifi: n.wifi))
        guard !n.wifi, n.buffer >= 100_000, b < n.buffer, !rough.contains(offered), !refused.contains(.mode(m)) else { return nil }
        return Advice(fix: .mode(m), title: "Your network is steady",
                      text: "Half an hour without a dropout. Everyday would play with \(Self.ms(b)) of delay in the receiver instead of \(Self.ms(n.buffer)).",
                      button: "Use Everyday", trouble: false, asks: true)
    }

    private static func ms(_ us: Int) -> String { String(format: "%g ms", Double(us) / 1000) }
}
