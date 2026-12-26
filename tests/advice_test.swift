// app/Advice.swift: what is suggested when the sound drops out, and when nothing is. make check. SPDX-License-Identifier: MPL-2.0
import Foundation

var failed = 0
func ck(_ what: String, _ ok: Bool) { if !ok { failed += 1; print("FAIL \(what)") } }

/// A receiver playing for a while: each step is one second of status.
struct Rig {
    var a = Advisor(), n = Advisor.Now(), t = 1000.0
    init(wifi: Bool, buffer: Int, cycle: Int, rough: Set<String> = []) {
        a = Advisor(rough: rough)
        n.receiver = "Living Room"; n.iface = "en0"; n.wifi = wifi; n.buffer = buffer; n.cycle = cycle; n.min = 10_000
        n.rate = 44_100; n.sent = 44_100; n.playing = true; n.stream = 1; n.dsdHow = [1, 1, 1, 0, 0]
        run(5)
    }
    mutating func run(_ s: Int) { for _ in 0..<s { t += 1; a.see(n, at: t) } }
    mutating func gap(_ times: Int = 1) { for _ in 0..<times { n.gaps += 4; run(1); run(5) } }
    mutating func dry(late: Bool) { if late { n.late += 1 }; n.dry += 1; run(1); run(5) }
    var fix: Advice.Fix? { a.advice?.fix }
}

@main struct Test {
    static func main() {
        var r = Rig(wifi: true, buffer: 20_000, cycle: 500)
        r.gap(2); ck("two dropouts are chance", r.fix == nil)
        r.gap(); ck("three: Everyday, by itself", r.fix == .mode(.everyday) && !r.a.advice!.asks)
        r.run(300); ck("it stays until it's read", r.fix == .mode(.everyday))
        r.run(400); ck("ten good minutes: gone", r.fix == nil)

        r = Rig(wifi: true, buffer: 20_000, cycle: 500)
        for _ in 0..<5 { r.gap(); r.run(100) }
        ck("one every 106 s isn't often", r.fix == nil)

        r = Rig(wifi: true, buffer: 200_000, cycle: 4_000)
        r.gap(3); ck("Everyday already: Smooth", r.fix == .mode(.smooth))
        r.n.buffer = 500_000; r.n.cycle = 1_000; r.run(1); ck("done: the advice goes", r.fix == nil)
        r.gap(3); ck("Smooth at the music's rate: nothing left", r.fix == nil)
        r.n.target = 1; r.n.sent = 352_800; r.run(5)
        r.gap(3); ck("Smooth, upsampled: the music's rate", r.fix == .output(0))

        r = Rig(wifi: true, buffer: 500_000, cycle: 1_000)
        r.n.target = 256; r.n.dsd = 256; r.n.sent = 352_800; r.run(5)
        r.gap(3); ck("DSD256: DSD128, by itself", r.fix == .output(128) && !r.a.advice!.asks)
        r.n.target = 1024; r.n.dsd = 1024; r.run(5)
        r.gap(3); ck("DSD512 isn't for this DAC: DSD256", r.fix == .output(256))
        r.n.target = 64; r.n.dsd = 64; r.run(5)
        r.gap(3); ck("DSD64: PCM, with a word on the volume", r.fix == .output(0) && r.a.advice!.text.contains("amp down") && r.a.advice!.asks)

        r = Rig(wifi: false, buffer: 5_000, cycle: 500)
        r.gap(3); ck("Quick on a cable: Everyday", r.fix == .mode(.everyday))
        r.a.refuse(); ck("Not Now", r.fix == nil)
        r.gap(3); ck("the refused one isn't offered again", r.fix == .mode(.smooth))
        r = Rig(wifi: false, buffer: 50_000, cycle: 500)
        r.gap(3); ck("never a smaller buffer against dropouts", r.fix == .mode(.smooth))
        r = Rig(wifi: true, buffer: 200_000, cycle: 500)
        r.gap(3); ck("the same buffer with fewer sends", r.fix == .mode(.everyday))

        r = Rig(wifi: false, buffer: 20_000, cycle: 500)
        r.n.processing = 8; r.run(5)
        for _ in 0..<3 { r.dry(late: true) }
        ck("the Mac was late: less processing", r.fix == .processing(4))
        r = Rig(wifi: false, buffer: 20_000, cycle: 500)
        r.n.processing = 8; r.run(5)
        for _ in 0..<3 { r.dry(late: false) }
        ck("the Mac was on time: the network", r.fix == .mode(.smooth))
        r = Rig(wifi: false, buffer: 20_000, cycle: 500)
        r.n.processing = 8; r.run(5)
        for _ in 0..<3 { r.n.late += 1; r.gap() }
        ck("packets lost on the way: the network", r.fix == .mode(.smooth))

        r = Rig(wifi: true, buffer: 20_000, cycle: 500)
        for i in 2..<8 { r.n.stream = i; r.n.gaps = 9; r.run(1); r.n.gaps = 12; r.run(10) }
        ck("the start of a stream doesn't count", r.fix == nil)
        r.n.playing = false; r.n.gaps += 50; r.run(10); ck("nor what comes while nothing plays", r.fix == nil)

        r = Rig(wifi: false, buffer: 500_000, cycle: 1_000)
        r.run(1700); ck("not yet half an hour", r.fix == nil)
        r.run(200); ck("steady on a cable: a shorter delay", r.fix == .mode(.everyday) && !r.a.advice!.trouble && r.a.advice!.asks)
        r.a.refuse(); r.run(4000); ck("refused: not again", r.fix == nil)
        var next = Rig(wifi: false, buffer: 500_000, cycle: 1_000, rough: r.a.rough)
        next.run(4000); ck("nor after a restart", next.fix == nil)
        r = Rig(wifi: false, buffer: 20_000, cycle: 500)
        r.gap(3); next = Rig(wifi: false, buffer: 500_000, cycle: 1_000, rough: r.a.rough)
        next.run(4000); ck("never back to what dropped out", next.fix == nil)
        r = Rig(wifi: true, buffer: 500_000, cycle: 1_000)
        r.run(4000); ck("Wi-Fi: left alone", r.fix == nil)
        r = Rig(wifi: false, buffer: 50_000, cycle: 500)
        r.run(4000); ck("50 ms: not worth a word", r.fix == nil)

        print(failed == 0 ? "ok   Advice: suggests what helps, and only then" : "\(failed) failed")
        exit(failed == 0 ? 0 : 1)
    }
}
