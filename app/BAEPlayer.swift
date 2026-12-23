// BAE Player: the BAE extension's popup, as a Mac window, driving eta-bae's engine.
// SPDX-License-Identifier: MPL-2.0
// Design: docs/designs/eta-bae.md, "Visual design" and item 13. Colours and layout follow
// bae/popup.html: paper, ink, soft, groove, calm (blue), asked (amber), the signal-path wire.
import AppKit
import ServiceManagement
import SwiftUI

// MARK: - BAE's palette (bae/popup.html :root), light and dark

extension Color {
    static func bae(_ light: UInt32, _ dark: UInt32) -> Color {
        Color(nsColor: NSColor(name: nil) { a in
            let v = a.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? dark : light
            return NSColor(srgbRed: CGFloat(v >> 16 & 255) / 255, green: CGFloat(v >> 8 & 255) / 255, blue: CGFloat(v & 255) / 255, alpha: 1)
        })
    }
    static let paper = bae(0xf4f5f7, 0x0d0d0c), ink = bae(0x16181d, 0xf6eddd), soft = bae(0x596070, 0x9d9686)
    static let groove = bae(0xd7dbe2, 0x2f2d29), calm = bae(0x2f6fd0, 0x6aa8ff), asked = bae(0xb96f0c, 0xf2ab3f)
    static let glow = bae(0xe8a33d, 0xe8a33d), tileBlue = bae(0x3478f6, 0x3478f6), alarm = bae(0xc2372d, 0xff766a)
}

let monoLabel = Font.system(size: 10.5, design: .monospaced)

// MARK: - Settings model

struct Preset: Codable, Identifiable, Equatable { var name: String; var link: String; var id: String { name } }

let tubes: [(String, String)] = [("300b", "300B"), ("845", "845"), ("6sn7", "6SN7"), ("12au7", "12AU7")]
let others: [(String, String)] = [("tape", "Tape"), ("vinyl", "Vinyl")]
let sats: [(String, String)] = [("soft", "Soft"), ("hard", "Hard"), ("asym", "Asymmetric"), ("gentle", "Gentle")]
/// Each model's drive and mix for 1% total harmonic at full level, worked out with the BAE extension's
/// own tubeHarmonics (popup.js HARMONICS_1PCT; keep the two in step). Custom takes its base model's.
let harmonics1pct: [String: (drive: Double, mix: Double)] = [
    "300b": (0, 40), "845": (0, 19), "6sn7": (0, 26), "12au7": (0, 30), "tape": (0, 34), "vinyl": (0, 39),
    "soft": (0, 14), "hard": (0.5, 52), "asym": (0, 9), "gentle": (0, 23),
]
let feeds = ["light", "medium", "strong", "mono", "resistor", "custom"]
let feedCodes: [String: UInt8] = ["light": 1, "medium": 2, "strong": 3, "custom": 4, "mono": 5, "resistor": 6]

@MainActor
final class Model: ObservableObject {
    let engine = AudioEngine()

    @Published var toneOn = true { didSet { engine.setTone(toneOn) } }
    @Published var bmOn = true
    @Published var bmHz = 40.0
    @Published var bmDb = 6.0
    // B-Mode's notch mode: its own centre, gain and Q, kept apart from the shelf's
    @Published var bmNotch = false
    @Published var nHz = 1000.0
    @Published var nDb = -6.0
    @Published var nQ = 2.0
    @Published var harmOn = false
    @Published var model = "300b"
    @Published var tubeBase = UserDefaults.standard.string(forKey: "tubeBase") ?? "300b"
    @Published var drive = 0.0
    @Published var mix = 100.0
    @Published var hp = 150.0
    @Published var levels: [Double] = [-40, -58, -73, -86, -98]
    @Published var phases: [Bool] = [true, true, true, true, true]
    @Published var xfOn = true
    @Published var xfMode = "light"
    @Published var fdb = 6.0
    @Published var fhz = 700.0
    @Published var fus = 280.0
    @Published var fres = 6.0
    @Published var fsrc = 0.0
    @Published var guardOn = true
    @Published var gain = UserDefaults.standard.double(forKey: "gain")
    @Published var os = UserDefaults.standard.object(forKey: "os") as? Int ?? 255
    @Published var name = "Default"
    @Published var presets: [Preset] = []
    @Published var note = ""
    @Published var harmonics: [Float] = [0, 0, 0, 0, 0]
    @Published var openAtLogin = SMAppService.mainApp.status == .enabled

    private var pending: DispatchWorkItem?
    private let presetsURL: URL = {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("BAE Player")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("presets.json")
    }()

    init() {
        let first = UserDefaults.standard.string(forKey: "current") == nil
        let saved = UserDefaults.standard.string(forKey: "current") ?? "https://bestaudioenhancer.com/p#v=1&n=Default&xf=light&bm=40&bdb=6"
        _ = load(link: saved)
        if first { mix = harmonics1pct["300b"]!.mix }   // a fresh install's Harmonics start at 1%
        if let data = try? Data(contentsOf: presetsURL) {
            if let list = try? JSONDecoder().decode([Preset].self, from: data) { presets = list }
            else { try? FileManager.default.moveItem(at: presetsURL, to: presetsURL.appendingPathExtension("bad")) }
        }
        if presets.isEmpty { presets = [Preset(name: "Default", link: saved)] }
        changed()
    }

    var anyEffect: Bool { bmOn || harmOn || xfOn }

    /// The base tube's 2nd-6th levels and phases (popup.js customModel); Custom bars are relative to it.
    var base: (levels: [Double], phases: [Double]) {
        let all = tubes + others
        let i = UInt8(all.firstIndex { $0.0 == tubeBase } ?? 0)
        var l: (Float, Float, Float, Float, Float) = (0, 0, 0, 0, 0), ph = l
        withUnsafeMutablePointer(to: &l) { lp in withUnsafeMutablePointer(to: &ph) { pp in
            lp.withMemoryRebound(to: Float.self, capacity: 5) { a in pp.withMemoryRebound(to: Float.self, capacity: 5) { b in _ = bae_tube_model(i, a, b) } } } }
        return ([l.0, l.1, l.2, l.3, l.4].map(Double.init), [ph.0, ph.1, ph.2, ph.3, ph.4].map(Double.init))
    }

    /// -10..+10 per bar: the size is the dB added over the base, the sign the phase against the base's own.
    var customValues: [Double] {
        let b = base
        return (0..<5).map { i in (phases[i] ? 1 : -1) * b.phases[i] * min(10, max(0, levels[i] - b.levels[i])) }
    }

    func setCustom(_ i: Int, _ v: Double) {
        let b = base
        phases[i] = (v < 0 ? -1 : 1) * b.phases[i] > 0
        levels[i] = b.levels[i] + abs(v)
        changed()
    }

    /// Custom starts from the previous model, as it sounds at full swing (popup.js tubePick).
    /// Light, Medium and Strong carry their own amount at 700 Hz and 280 µs (popup.js FEED_PRESETS).
    func pickFeed(_ mode: String) {
        xfMode = mode
        if let db = ["light": 9.5, "medium": 6.0, "strong": 4.5][mode] { fdb = db; fhz = 700; fus = 280 }
        changed()
    }

    /// Moving a preset's slider makes it Custom, as in the extension.
    func feedMoved() {
        if ["light", "medium", "strong"].contains(xfMode) { xfMode = "custom" }
        changed()
    }

    func pickModel(_ new: String) {
        if new == "custom" && model != "custom" {
            if (tubes + others).contains(where: { $0.0 == model }) { tubeBase = model }
            UserDefaults.standard.set(tubeBase, forKey: "tubeBase")
            let b = base
            levels = b.levels
            phases = b.phases.map { $0 > 0 }
        }
        model = new
        let d = harmonics1pct[new == "custom" ? tubeBase : new] ?? harmonics1pct["300b"]!
        drive = d.drive
        mix = d.mix
        changed()
    }
    var isSaturator: Bool { sats.contains { $0.0 == model } }

    var settings: bae_settings {
        var s = bae_settings()
        bae_settings_default(&s)
        s.bmode = bmOn ? 1 : 0; s.bmode_hz = Float(bmHz); s.bmode_db = Float(bmDb)
        s.bell = bmNotch ? 1 : 0; s.bell_hz = Float(nHz); s.bell_db = Float(nDb); s.bell_q = Float(nQ)
        if harmOn {
            if let i = tubes.firstIndex(where: { $0.0 == model }) { s.harm_kind = 1; s.harm_index = UInt8(i) }
            else if let i = others.firstIndex(where: { $0.0 == model }) { s.harm_kind = 1; s.harm_index = UInt8(4 + i) }
            else if let i = sats.firstIndex(where: { $0.0 == model }) { s.harm_kind = 3; s.sat = UInt8(i) }
            else { s.harm_kind = 2 }
        }
        s.drive_db = Float(isSaturator ? drive : min(drive, 5)); s.mix = Float(mix / 100); s.hp_hz = Float(hp)
        s.levels = (Float(levels[0]), Float(levels[1]), Float(levels[2]), Float(levels[3]), Float(levels[4]))
        let p = phases.map { Float($0 ? 1 : -1) }
        s.phases = (p[0], p[1], p[2], p[3], p[4])
        s.feed = xfOn ? feedCodes[xfMode] ?? 1 : 0
        s.feed_db = Float(fdb); s.feed_hz = Float(fhz); s.feed_us = Float(fus); s.feed_res = Float(fres); s.feed_src = Float(fsrc)
        s.guard = guardOn ? 1 : 0
        s.gain_db = Float(gain)
        s.os = UInt8(os)
        bae_settings_set_name(&s, name)
        return s
    }

    var link: String {
        var s = settings
        var buf = [CChar](repeating: 0, count: 2048)
        return bae_preset_format(&s, &buf, buf.count) >= 0 ? String(cString: buf) : ""
    }

    /// Reads a BAE preset link into the controls. Returns the parser's code (0, 1 or -1).
    @discardableResult
    func load(link text: String) -> Int32 {
        var s = bae_settings(), msg = [CChar](repeating: 0, count: 512)
        let r = bae_preset_parse(text, &s, &msg, msg.count)
        note = String(cString: msg)
        guard r >= 0 else { return r }
        bmOn = s.bmode == 1; bmHz = Double(s.bmode_hz); bmDb = Double(s.bmode_db)
        bmNotch = s.bell == 1; nHz = Double(s.bell_hz); nDb = Double(s.bell_db); nQ = Double(s.bell_q)
        harmOn = s.harm_kind != 0
        switch s.harm_kind {
        case 1: model = s.harm_index < 4 ? tubes[Int(s.harm_index)].0 : others[Int(s.harm_index) - 4].0
        case 2: model = "custom"
        case 3: model = sats[Int(s.sat)].0
        default: break
        }
        drive = Double(s.drive_db); mix = Double(s.mix * 100); hp = Double(s.hp_hz)
        levels = [s.levels.0, s.levels.1, s.levels.2, s.levels.3, s.levels.4].map(Double.init)
        phases = [s.phases.0, s.phases.1, s.phases.2, s.phases.3, s.phases.4].map { $0 > 0 }
        xfOn = s.feed != 0
        if let m = feedCodes.first(where: { $0.value == s.feed })?.key { xfMode = m }
        fdb = Double(s.feed_db); fhz = Double(s.feed_hz); fus = Double(s.feed_us); fres = Double(s.feed_res); fsrc = Double(s.feed_src)
        guardOn = s.guard == 1
        var nb = [CChar](repeating: 0, count: 256)
        bae_settings_get_name(&s, &nb, nb.count)
        name = String(cString: nb)
        return r
    }

    /// Any control moved: the audio hears it at once (next callback); saving and the harmonic
    /// bars, which cost more, follow 80 ms after the last move, off the main thread for the bars.
    func changed() {
        let s = settings
        engine.apply(s)
        pending?.cancel()
        let work = DispatchWorkItem { [weak self] in
            MainActor.assumeIsolated {
                guard let self else { return }
                UserDefaults.standard.set(self.link, forKey: "current")
                UserDefaults.standard.set(self.gain, forKey: "gain")
                UserDefaults.standard.set(self.os, forKey: "os")
                DispatchQueue.global(qos: .userInitiated).async {
                    var s = s
                    var h: (Float, Float, Float, Float, Float) = (0, 0, 0, 0, 0)
                    withUnsafeMutablePointer(to: &h) { $0.withMemoryRebound(to: Float.self, capacity: 5) { bae_harmonics_percent(&s, $0) } }
                    DispatchQueue.main.async { self.harmonics = [h.0, h.1, h.2, h.3, h.4] }
                }
            }
        }
        pending = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.08, execute: work)
    }

    func savePreset(_ n: String) {
        let clean = n.trimmingCharacters(in: .whitespaces)
        guard !clean.isEmpty else { note = "Name this sound first."; return }
        name = clean
        presets = [Preset(name: clean, link: link)] + presets.filter { $0.name != clean }
        presets = Array(presets.prefix(50))
        storePresets()
        note = ""
    }

    func deletePreset(_ p: Preset) { presets.removeAll { $0 == p }; storePresets() }
    func use(_ p: Preset) { load(link: p.link); changed() }
    private func storePresets() { try? JSONEncoder().encode(presets).write(to: presetsURL) }

    func setOpenAtLogin(_ on: Bool) {
        do { if on { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() } } catch { note = error.localizedDescription }
        openAtLogin = SMAppService.mainApp.status == .enabled
    }
}

// MARK: - Small pieces in BAE's style

struct BAESwitch: View {
    @Binding var on: Bool
    var knob: Color = .paper
    var body: some View {
        Capsule().fill(on ? Color.white : Color.groove).frame(width: 44, height: 26)
            .overlay(Circle().fill(on ? knob : Color.paper).frame(width: 18, height: 18).offset(x: on ? 9 : -9))
            .animation(.spring(response: 0.25, dampingFraction: 0.7), value: on)
            .onTapGesture { on.toggle() }
            .accessibilityAddTraits(.isButton)
    }
}

struct Knob: View {
    let label: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    let step: Double
    let format: (Double) -> String
    var tint: Color = .calm
    let onChange: () -> Void
    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack { Text(label).foregroundStyle(Color.ink); Spacer(); Text(format(value)).foregroundStyle(Color.soft).monospacedDigit() }
            Slider(value: Binding(get: { value }, set: { v in   // only a drag reports a change, not a preset setting the value
                let n = (v / step).rounded() * step
                if n != value { value = n; onChange() }
            }), in: range).tint(tint)
        }.padding(.top, 8)
    }
}

struct Pills: View {
    let items: [(String, String)]
    @Binding var selection: String
    let onChange: () -> Void
    var round = false
    var body: some View {
        FlowRow(spacing: 5) {
            ForEach(items, id: \.0) { key, title in
                let on = selection == key
                Text(title).font(.system(size: 12)).foregroundStyle(on ? Color.calm : Color.ink)
                    .padding(.horizontal, 9).padding(.vertical, 4)
                    .background(RoundedRectangle(cornerRadius: round ? 999 : 6).stroke(on ? Color.calm : Color.groove, lineWidth: 1))
                    .overlay(RoundedRectangle(cornerRadius: round ? 999 : 6).stroke(Color.calm.opacity(on ? 0.4 : 0), lineWidth: 3))
                    .contentShape(Rectangle())
                    .onTapGesture { selection = key; onChange() }
            }
        }.padding(.top, 10)
    }
}

struct FlowRow: Layout {
    var spacing: CGFloat = 5
    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let w = proposal.width ?? 400
        var x: CGFloat = 0, y: CGFloat = 0, row: CGFloat = 0
        for s in subviews {
            let sz = s.sizeThatFits(.unspecified)
            if x + sz.width > w, x > 0 { x = 0; y += row + spacing; row = 0 }
            x += sz.width + spacing; row = max(row, sz.height)
        }
        return CGSize(width: w, height: y + row)
    }
    func placeSubviews(in b: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        var x = b.minX, y = b.minY, row: CGFloat = 0
        for s in subviews {
            let sz = s.sizeThatFits(.unspecified)
            if x + sz.width > b.maxX, x > b.minX { x = b.minX; y += row + spacing; row = 0 }
            s.place(at: CGPoint(x: x, y: y), proposal: .unspecified)
            x += sz.width + spacing; row = max(row, sz.height)
        }
    }
}

/// A card on the signal-path wire: its round button sits on the wire (12 pt in, 12 pt down).
struct PathCard<Content: View>: View {
    let lit: Color?
    var offWire = false
    var tapBubble: (() -> Void)?
    @ViewBuilder let content: () -> Content
    var body: some View {
        ZStack(alignment: .topLeading) {
            content().padding(.leading, 40).padding(.trailing, 12).padding(.vertical, 10)
                .frame(maxWidth: .infinity, alignment: .leading)
            Circle().fill(lit ?? Color.paper).frame(width: 16, height: 16)
                .overlay(Circle().stroke(lit ?? Color.groove, lineWidth: 2))
                .shadow(color: (lit ?? .clear).opacity(0.4), radius: 1.5)
                .padding(12)
                .contentShape(Circle())
                .onTapGesture { tapBubble?() }
        }
        .background(RoundedRectangle(cornerRadius: 16).fill(Color.paper))
        .overlay(RoundedRectangle(cornerRadius: 16).stroke(lit ?? Color.groove, lineWidth: lit == nil ? 1 : 1.5))
        .overlay(RoundedRectangle(cornerRadius: 16).stroke((lit ?? .clear).opacity(0.4), lineWidth: 4).padding(-1.5))
        .padding(.leading, offWire ? 22 : 0)
        .padding(.top, 8)
        .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: offWire)   // BAE's --tone-glide
    }
}

// MARK: - Graphs

/// B-Mode's notch: 10 Hz to 40 kHz, -12..+12 dB, the filter's own curve (the analogue peaking response,
/// which the digital filter matches below a few kHz of its rate's Nyquist), its point to drag, and the
/// scroll wheel over it to set Q.
struct NotchGraph: View {
    @Binding var hz: Double
    @Binding var db: Double
    @Binding var q: Double
    let onChange: () -> Void
    static let lo = 10.0, hi = 40000.0, range = 12.0

    static func hz(_ f: Double) -> String { f >= 1000 ? String(format: f >= 10000 ? "%.0f kHz" : "%.2g kHz", f / 1000) : "\(Int(f.rounded())) Hz" }
    static func db(_ d: Double) -> String { (d > 0 ? "+" : d < 0 ? "\u{2212}" : "") + String(format: d.truncatingRemainder(dividingBy: 1) == 0 ? "%.0f dB" : "%.1f dB", abs(d)) }
    static func stepQ(_ q: Double, _ dir: Double) -> Double { min(max(((q + dir * (q < 2 ? 0.1 : q < 6 ? 0.5 : 1)) * 10).rounded() / 10, 0.1), 20) }
    static func wheelQ(_ q: Double, _ d: Double) -> Double { min(max((q * pow(1.04, d) * 10).rounded() / 10, 0.1), 20) }
    /// The peaking filter's gain at f (dB), from its analogue prototype.
    static func gain(_ f: Double, _ hz: Double, _ db: Double, _ q: Double) -> Double {
        let a = pow(10, db / 40), r = f / hz, k = r * r - 1
        return 10 * log10((k * k + pow(r * a / q, 2)) / (k * k + pow(r / (a * q), 2)))
    }

    var body: some View {
        GeometryReader { g in
            let w = g.size.width, h = g.size.height
            let x = { (f: Double) -> CGFloat in w * CGFloat(log(f / Self.lo) / log(Self.hi / Self.lo)) }
            let y = { (d: Double) -> CGFloat in h / 2 - CGFloat(d / Self.range) * (h / 2 - 8) }
            ZStack(alignment: .topLeading) {
                Canvas { c, _ in
                    for f in [100.0, 1000, 10000] {   // decades
                        var p = Path(); p.move(to: CGPoint(x: x(f), y: 0)); p.addLine(to: CGPoint(x: x(f), y: h))
                        c.stroke(p, with: .color(Color.groove), lineWidth: 1)
                    }
                    var z = Path(); z.move(to: CGPoint(x: 0, y: y(0))); z.addLine(to: CGPoint(x: w, y: y(0)))
                    c.stroke(z, with: .color(Color.groove), lineWidth: 1)
                    var curve = Path()
                    for i in 0...240 {
                        let f = Self.lo * pow(Self.hi / Self.lo, Double(i) / 240)
                        let pt = CGPoint(x: x(f), y: y(Self.gain(f, hz, db, q)))
                        if i == 0 { curve.move(to: pt) } else { curve.addLine(to: pt) }
                    }
                    c.stroke(curve, with: .color(Color.calm), lineWidth: 2)
                }
                ForEach([(100.0, "100"), (1000, "1k"), (10000, "10k")], id: \.0) { f, t in
                    Text(t).font(.system(size: 10)).foregroundStyle(Color.soft).position(x: x(f), y: h - 7)
                }
                Circle().fill(Color.calm).frame(width: 14, height: 14).position(x: x(hz), y: y(db))
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0).onChanged { v in
                let f = Self.lo * pow(Self.hi / Self.lo, min(max(v.location.x / w, 0), 1))
                hz = f < 100 ? f.rounded() : f < 1000 ? (f / 5).rounded() * 5 : (f / 50).rounded() * 50
                db = min(max(((h / 2 - v.location.y) / (h / 2 - 8) * Self.range * 2).rounded() / 2, -10), 10)
                onChange()
            })
            .onScrollWheel { d in q = Self.wheelQ(q, d); onChange() }
        }
        .frame(height: 150)
        .background(RoundedRectangle(cornerRadius: 8).fill(Color.paper))
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(Color.groove))
    }
}

/// The scroll wheel over a view, while the pointer is on it: SwiftUI on macOS gives views no wheel
/// events of their own. It takes the wheel, so the page doesn't scroll meanwhile.
struct ScrollWheelModifier: ViewModifier {
    let action: (Double) -> Void
    @State private var monitor: Any?
    func body(content: Content) -> some View {
        content.onHover { inside in
            if inside, monitor == nil {
                monitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { e in
                    let d = Double(e.scrollingDeltaY) * (e.hasPreciseScrollingDeltas ? 0.1 : 1)
                    if d != 0 { action(d) }
                    return nil
                }
            } else if !inside, let m = monitor {
                NSEvent.removeMonitor(m)
                monitor = nil
            }
        }
        .onDisappear { if let m = monitor { NSEvent.removeMonitor(m); monitor = nil } }
    }
}

extension View {
    func onScrollWheel(_ action: @escaping (Double) -> Void) -> some View { modifier(ScrollWheelModifier(action: action)) }
}

/// popup.js drawBeef: 5 Hz-1 kHz, -15..+15 dB, the three presets as curves (click to pick), your
/// own dashed, a point to drag, and lenses on the axes to drag (frequency below, amount at left).
struct ShelfGraph: View {
    @Binding var hz: Double
    @Binding var db: Double
    let on: Bool
    let onChange: () -> Void
    @State private var drag: String?

    static let x0 = 46.0, x1 = 296.0, yt = 8.0, yb = 160.0, lx = 21.0, ly = 180.0, presets = [10.0, 20, 40]
    static func gx(_ f: Double) -> Double { x0 + (x1 - x0) * log(f / 5) / log(1000.0 / 5) }
    static func gy(_ d: Double) -> Double { yt + (yb - yt) * (15 - d) / 30 }
    static func fAt(_ x: Double) -> Double { 5 * pow(1000.0 / 5, (x - x0) / (x1 - x0)) }
    static func dbAt(_ y: Double) -> Double { 15 - (y - yt) * 30 / (yb - yt) }
    /// page.js beefShelf's lift at f Hz: `db` at hz, levelling off 2 dB further (popup.js beefLiftDb).
    static func lift(_ hz: Double, _ f: Double, _ db: Double) -> Double {
        guard db != 0 else { return 0 }
        let a = abs(db), top2 = pow(10, (a + 2) / 10), at = pow(10, a / 10), pole2 = hz * hz * (at - 1) / (top2 - at)
        return (db < 0 ? -1 : 1) * 10 * log10((top2 * pole2 + f * f) / (pole2 + f * f))
    }

    private var custom: Bool { db != 12 || !Self.presets.contains(hz) }
    private var accent: Color { !on ? .soft : hz > 100 ? .alarm : db < 0 ? .asked : .calm }

    var body: some View {
        GeometryReader { geo in
            let k = geo.size.width / 302
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
                let x = Self.gx(hz), y = Self.gy(db)
                func line(_ a: CGPoint, _ b: CGPoint, _ c: Color, _ w: CGFloat = 1, dash: [CGFloat] = [], opacity: Double = 1) {
                    var p = Path(); p.move(to: a); p.addLine(to: b)
                    ctx.stroke(p, with: .color(c.opacity(opacity)), style: StrokeStyle(lineWidth: w, dash: dash))
                }
                func label(_ t: String, _ at: CGPoint, _ o: Double) { ctx.draw(Text(t).font(.system(size: 12)).foregroundColor(.soft.opacity(o)), at: at) }
                let fade = { (d: Double, near: Double, far: Double) in d < near ? 0 : min(1, d / far) }
                for f in [10.0, 20, 40, 100, 200, 500, 1000] {
                    line(CGPoint(x: Self.gx(f), y: Self.yt), CGPoint(x: Self.gx(f), y: Self.yb), .groove)
                    label(f >= 1000 ? "1k" : "\(Int(f))", CGPoint(x: Self.gx(f), y: Self.ly), fade(abs(Self.gx(f) - x), 30, 60))
                }
                for d in [-12.0, -6, 0, 6, 12] {
                    line(CGPoint(x: Self.x0, y: Self.gy(d)), CGPoint(x: Self.x1, y: Self.gy(d)), d == 0 ? .soft : .groove, opacity: d == 0 ? 0.5 : 1)
                    label(d == 0 ? "0" : String(format: "%+.0f", d).replacingOccurrences(of: "-", with: "\u{2212}"), CGPoint(x: Self.lx, y: Self.gy(d)), fade(abs(Self.gy(d) - y), 22, 46))
                }
                if hz > 100 { line(CGPoint(x: Self.gx(100), y: Self.yb), CGPoint(x: Self.gx(500), y: Self.yb), .alarm, 2, opacity: 0.5) }
                func curve(_ h: Double, _ d: Double) -> Path {
                    var p = Path()
                    for i in 0...80 {
                        let f = 5 * pow(200, Double(i) / 80), pt = CGPoint(x: Self.gx(f), y: Self.gy(Self.lift(h, f, d)))
                        i == 0 ? p.move(to: pt) : p.addLine(to: pt)
                    }
                    return p
                }
                let lit = on && !custom ? hz : 0
                for p in Self.presets.filter({ $0 != lit }) + Self.presets.filter({ $0 == lit }) {
                    ctx.stroke(curve(p, 12), with: .color(p == lit ? accent : Color.soft.opacity(0.55)), lineWidth: p == lit ? 2.5 : 1.5)
                }
                if custom { ctx.stroke(curve(hz, db), with: .color(accent), style: StrokeStyle(lineWidth: 2.5, dash: [4, 3])) }
                line(CGPoint(x: x, y: y), CGPoint(x: x, y: Self.ly - 17), accent, dash: [2, 3], opacity: 0.6)
                line(CGPoint(x: Self.lx + 18, y: y), CGPoint(x: x, y: y), accent, dash: [2, 3], opacity: 0.6)
                let r = drag == "dot" ? 7.0 : 5.5
                ctx.fill(Path(ellipseIn: CGRect(x: x - r, y: y - r, width: 2 * r, height: 2 * r)), with: .color(accent))
                ctx.stroke(Path(ellipseIn: CGRect(x: x - r, y: y - r, width: 2 * r, height: 2 * r)), with: .color(.paper), lineWidth: 2)
                func lens(_ c: CGPoint, _ v: String, _ unit: String, _ active: Bool) {
                    ctx.fill(Path(ellipseIn: CGRect(x: c.x - 17, y: c.y - 17, width: 34, height: 34)), with: .color(.paper))
                    ctx.stroke(Path(ellipseIn: CGRect(x: c.x - 17, y: c.y - 17, width: 34, height: 34)), with: .color(accent), lineWidth: active ? 2.5 : 1.5)
                    ctx.stroke(Path(ellipseIn: CGRect(x: c.x - 14, y: c.y - 14, width: 28, height: 28)), with: .color(.groove), lineWidth: 1)
                    ctx.draw(Text(v).font(.system(size: 14, weight: .semibold)).foregroundColor(accent), at: CGPoint(x: c.x, y: c.y - 2))
                    ctx.draw(Text(unit).font(.system(size: 8)).foregroundColor(.soft), at: CGPoint(x: c.x, y: c.y + 9))
                }
                lens(CGPoint(x: x, y: Self.ly), "\(Int(hz))", "Hz", drag == "hz")
                lens(CGPoint(x: Self.lx, y: y), db == 0 ? "0" : String(format: "%+.0f", db).replacingOccurrences(of: "-", with: "\u{2212}"), "dB", drag == "db")
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { g in
                    let q = CGPoint(x: g.location.x / k, y: g.location.y / k)
                    if drag == nil {
                        let s = CGPoint(x: g.startLocation.x / k, y: g.startLocation.y / k)
                        let near = { (a: Double, b: Double, r: Double) in hypot(s.x - a, s.y - b) < r }
                        drag = near(Self.gx(hz), Self.gy(db), 14) ? "dot" : near(Self.gx(hz), Self.ly, 20) ? "hz" : near(Self.lx, Self.gy(db), 20) ? "db" : "tap"
                    }
                    switch drag {
                    case "dot": set(Self.fAt(q.x), Self.dbAt(q.y))
                    case "hz": set(Self.fAt(q.x), db)
                    case "db": set(hz, Self.dbAt(q.y))
                    default: break
                    }
                }
                .onEnded { g in
                    if drag == "tap" {   // a click on a preset curve picks it
                        let q = CGPoint(x: g.location.x / k, y: g.location.y / k), f = Self.fAt(q.x)
                        if let p = Self.presets.first(where: { abs(Self.gy(Self.lift($0, f, 12)) - q.y) < 7 }) { set(p, 12) }
                    }
                    drag = nil
                })
        }
        .aspectRatio(302.0 / 200.0, contentMode: .fit)
        .padding(.top, 10)
        .accessibilityElement()
        .accessibilityLabel("B-Mode: \(Int(db)) dB at \(Int(hz)) Hz")
        .accessibilityAdjustableAction { dir in set(hz, db + (dir == .increment ? 1 : -1)) }
    }

    private func set(_ h: Double, _ d: Double) {
        let nh = min(500, max(5, h.rounded())), nd = min(12, max(-12, d.rounded()))
        guard nh != hz || nd != db else { return }
        hz = nh; db = nd
        onChange()
    }
}

let ohms: [Int: String] = [-1: "0.1 Ω", 0: "1 Ω", 1: "10 Ω", 2: "100 Ω", 3: "1 kΩ", 4: "10 kΩ", 5: "100 kΩ", 6: "1 MΩ"]

/// popup.js drawResistor: what reaches the other channel through a resistor bridging left and right,
/// the circuit, and the level against the resistor (1 Ω to 1 MΩ) for this source.
struct ResistorDrawing: View {
    let res: Double, src: Double, on: Bool
    var body: some View {
        GeometryReader { geo in
            let k = geo.size.width / 300
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
                let r = res, o = src, db = -20 * log10(1 + pow(10, r - o))
                let blue: Color = on ? .calm : .soft
                func text(_ t: String, _ x: Double, _ y: Double, size: CGFloat = 10, color: Color = .soft, weight: Font.Weight = .regular, anchor: UnitPoint = .leading) {
                    ctx.draw(Text(t).font(.system(size: size, weight: weight)).foregroundColor(color), at: CGPoint(x: x, y: y), anchor: anchor)
                }
                func line(_ x1: Double, _ y1: Double, _ x2: Double, _ y2: Double, _ c: Color, _ w: CGFloat = 1, dash: [CGFloat] = [], opacity: Double = 1) {
                    var p = Path(); p.move(to: CGPoint(x: x1, y: y1)); p.addLine(to: CGPoint(x: x2, y: y2))
                    ctx.stroke(p, with: .color(c.opacity(opacity)), style: StrokeStyle(lineWidth: w, dash: dash))
                }
                text(db > -0.05 ? "0 dB" : "\u{2212}\(Int(abs(db).rounded())) dB", 0, 8, size: 13, color: on ? .ink : .soft, weight: .semibold)
                text("each channel into the other", 0, 22)
                let y1 = 46.0, y2 = 78.0, xl = 150.0, xr = 290.0, rx = 230.0
                text("L", xl - 6, y1, anchor: .trailing); text("R", xl - 6, y2, anchor: .trailing)
                for y in [y1, y2] {
                    line(xl, y, xr, y, .ink, 1.5, opacity: 0.6)
                    let box = Path(roundedRect: CGRect(x: xl, y: y - 5, width: 22, height: 10), cornerRadius: 2)
                    ctx.fill(box, with: .color(.paper)); ctx.stroke(box, with: .color(.soft))
                }
                text(ohms[Int(o)] ?? "", xl + 11, y1 - 11, size: 8, anchor: .center)
                var zig = Path(); zig.move(to: CGPoint(x: rx, y: y1)); zig.addLine(to: CGPoint(x: rx, y: y1 + 6))
                for i in 0..<6 { zig.addLine(to: CGPoint(x: rx + (i % 2 == 1 ? -5 : 5), y: y1 + 9 + Double(i) * 3.3)) }
                zig.addLine(to: CGPoint(x: rx, y: y2 - 6)); zig.addLine(to: CGPoint(x: rx, y: y2))
                ctx.stroke(zig, with: .color(blue), lineWidth: max(0.6, 3 - r * 0.4))
                text(ohms[Int(r)] ?? "", rx + 10, (y1 + y2) / 2, color: blue)
                for y in [y1, y2] { ctx.fill(Path(ellipseIn: CGRect(x: rx - 2.5, y: y - 2.5, width: 5, height: 5)), with: .color(blue)) }
                var arrow = Path()
                arrow.move(to: CGPoint(x: rx - 14, y: y1 + 4)); arrow.addQuadCurve(to: CGPoint(x: rx - 14, y: y2 - 4), control: CGPoint(x: rx - 22, y: (y1 + y2) / 2))
                arrow.move(to: CGPoint(x: rx - 18, y: y2 - 9)); arrow.addLine(to: CGPoint(x: rx - 14, y: y2 - 4)); arrow.addLine(to: CGPoint(x: rx - 10, y: y2 - 9))
                ctx.stroke(arrow, with: .color(blue.opacity(max(0.08, pow(10, db / 40)))), lineWidth: 1.5)
                // Level against the resistor for this source: 1 Ω to 1 MΩ, 0 to -140 dB.
                let gx0 = 26.0, gx1 = 296.0, gy0 = 104.0, gy1 = 176.0
                let X = { (v: Double) in gx0 + v / 6 * (gx1 - gx0) }, Y = { (d: Double) in gy0 + min(1, -d / 140) * (gy1 - gy0) }
                for d in [0.0, -40, -80, -120] {
                    line(gx0, Y(d), gx1, Y(d), .groove)
                    text(d == 0 ? "0" : "\u{2212}\(Int(-d))", gx0 - 4, Y(d), size: 8, anchor: .trailing)
                }
                for v in [0, 2, 4, 6] { text(ohms[v] ?? "", X(Double(v)), gy1 + 9, size: 8, anchor: v == 6 ? .trailing : .center) }
                ctx.fill(Path(CGRect(x: gx0, y: Y(0), width: gx1 - gx0, height: Y(-12) - Y(0))), with: .color(blue.opacity(0.12)))
                text("crossfeed range", gx1 - 2, Y(-6), size: 8, color: blue, anchor: .trailing)
                var c = Path()
                for i in 0...60 {
                    let pt = CGPoint(x: X(Double(i) / 10), y: Y(-20 * log10(1 + pow(10, Double(i) / 10 - o))))
                    i == 0 ? c.move(to: pt) : c.addLine(to: pt)
                }
                ctx.stroke(c, with: .color(blue), lineWidth: 2)
                line(X(r), gy0, X(r), gy1, blue, dash: [2, 3], opacity: 0.6)
                ctx.fill(Path(ellipseIn: CGRect(x: X(r) - 4.5, y: Y(db) - 4.5, width: 9, height: 9)), with: .color(blue))
            }
        }
        .aspectRatio(300.0 / 190.0, contentMode: .fit)
        .padding(.top, 10)
        .accessibilityLabel("Resistor crossfeed: \(ohms[Int(res)] ?? "") from a \(ohms[Int(src)] ?? "") source")
    }
}

/// popup.js drawCustomGraph: drag a bar up or down; above the line is in phase, below flipped.
struct CustomBars: View {
    let values: [Double]
    let set: (Int, Double) -> Void
    @State private var bar = -1
    static let x0 = 34.0, w = 246.0, y0 = 8.0, h = 112.0

    var body: some View {
        GeometryReader { geo in
            let k = geo.size.width / 300
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
                let mid = Self.y0 + Self.h / 2, at = { (v: Double) in mid - v / 10 * Self.h / 2 }
                for (v, t) in [(10.0, "+10"), (5, "+5"), (0, "0"), (-5, "\u{2212}5"), (-10, "\u{2212}10")] {
                    var p = Path(); p.move(to: CGPoint(x: Self.x0, y: at(v))); p.addLine(to: CGPoint(x: Self.x0 + Self.w, y: at(v)))
                    ctx.stroke(p, with: .color(v == 0 ? .soft : .groove))
                    ctx.draw(Text(t).font(.system(size: 11)).foregroundColor(.soft), at: CGPoint(x: Self.x0 - 12, y: at(v)))
                }
                for (y, t) in [(Self.y0 + Self.h / 4, "in phase"), (Self.y0 + Self.h * 3 / 4, "flipped")] {
                    var c = ctx
                    c.translateBy(x: Self.x0 + Self.w + 12, y: y)
                    c.rotate(by: .degrees(-90))
                    c.draw(Text(t).font(.system(size: 10)).foregroundColor(.soft), at: .zero)
                }
                let slot = Self.w / 5
                for (i, v) in values.enumerated() {
                    let x = Self.x0 + Double(i) * slot + slot * 0.2, bw = slot * 0.6
                    let top = min(at(v), mid), height = max(1, abs(at(v) - mid))
                    ctx.fill(Path(roundedRect: CGRect(x: x, y: top, width: bw, height: height), cornerRadius: 3), with: .color(i % 2 == 0 ? .calm : .asked))
                    let n = Int(v.rounded())
                    ctx.draw(Text(n > 0 ? "+\(n)" : n < 0 ? "\u{2212}\(-n)" : "0").font(.system(size: 11, weight: .semibold)).foregroundColor(.ink),
                             at: CGPoint(x: x + bw / 2, y: v >= 0 ? top - 8 : top + height + 8))
                    ctx.draw(Text(["2nd", "3rd", "4th", "5th", "6th"][i]).font(.system(size: 11)).foregroundColor(.soft),
                             at: CGPoint(x: Self.x0 + Double(i) * slot + slot / 2, y: Self.y0 + Self.h + 20))
                }
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { g in
                    let vx = g.location.x / k, vy = g.location.y / k
                    if bar < 0 { bar = max(0, min(4, Int((g.startLocation.x / k - Self.x0) / (Self.w / 5)))) }
                    let v = (max(-1, min(1, (Self.y0 + Self.h / 2 - vy) / (Self.h / 2))) * 10).rounded()
                    _ = vx
                    if v != values[bar] { set(bar, v) }
                }
                .onEnded { _ in bar = -1 })
        }
        .aspectRatio(2, contentMode: .fit)
        .padding(.top, 10)
    }
}

struct HarmonicBars: View {
    let values: [Float]
    var body: some View {
        Canvas { ctx, size in
            let left: CGFloat = 50, h = size.height - 30, top: CGFloat = 14
            func lg(_ v: Double) -> CGFloat { CGFloat(max(0, (log10(max(v, 0.001)) + 3) / 4)) }
            for t in [10.0, 1, 0.1, 0.01, 0.001] {
                let yy = top + h - lg(t) * h
                var p = Path(); p.move(to: CGPoint(x: left, y: yy)); p.addLine(to: CGPoint(x: size.width, y: yy))
                ctx.stroke(p, with: .color(.groove))
                ctx.draw(Text("\(t.formatted())%").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: left - 22, y: yy))
            }
            let bw = (size.width - left - 20) / 5
            for (i, v) in values.enumerated() {
                let bh = lg(Double(v)) * h, xx = left + 12 + CGFloat(i) * bw
                ctx.fill(Path(roundedRect: CGRect(x: xx, y: top + h - bh, width: bw - 14, height: bh), cornerRadius: 3), with: .color(i % 2 == 0 ? .calm : .asked))
                ctx.draw(Text(v < 0.1 ? String(format: "%.3f%%", v) : String(format: "%.2f%%", v)).font(.system(size: 10, weight: .medium)).foregroundColor(.ink),
                         at: CGPoint(x: xx + (bw - 14) / 2, y: top + h - bh - 8))
                ctx.draw(Text(["2nd", "3rd", "4th", "5th", "6th"][i]).font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: xx + (bw - 14) / 2, y: top + h + 12))
            }
        }.frame(height: 160).padding(.top, 10)
    }
}

/// popup.js drawFeedStage: where the sound sits. Delay sets the width (through a 630 µs head), amount
/// how far sound leaves the head, cutoff how deep the stage goes.
struct Stage: View {
    let mode: String, db: Double, us: Double, hz: Double, on: Bool
    static let dots: [(Double, Double)] = [(-0.95, 0.15), (-0.6, 0.55), (-0.3, 0.95), (0, 0.3), (0.05, 0.75), (0.35, 1), (0.65, 0.45), (0.9, 0.1),
        (-0.15, 0.05), (0.5, 0.8), (-0.8, 0.85), (0.2, 0.5), (-0.45, 0.25), (0.8, 0.7), (-0.05, 0.55)]

    var body: some View {
        GeometryReader { geo in
            let k = geo.size.width / 300
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
                let mono = mode == "mono", d = mono ? 0 : db
                let kk = min(1, pow(10, -d / 20) / 0.6), e = pow(kk, 0.7), m = mono ? 1.0 : 0
                let angle = asin(min(1, us / 630)) * 180 / .pi
                let dull = min(1, 700 / hz), far = !mono && us > 630
                let cx = 150.0, front = 124.0, deep = 88.0, sq = 18.0
                let sinA = sin(max(angle, 6) * .pi / 180)
                let half = mono ? 16 : 132 * sinA, depth = mono ? deep : deep * e * (0.6 + 0.4 * dull)
                let hw = { (t: Double) in min(146, half * 1.12 * (1 + 0.25 * t)) }, back = front - depth
                let bow = mono ? 0 : e * 40 * pow(sinA, 1.3)
                let yAt = { (base: Double, pan: Double, t: Double) in base - bow * (1 + 0.4 * t) * (1 - pan * pan) }
                let blue: Color = on ? .calm : .soft, line: Color = far && on ? .glow : blue
                if e > 0.02 {
                    var p = Path()
                    for i in 0...24 { let pan = -1 + Double(i) / 12; let pt = CGPoint(x: cx + pan * hw(0), y: yAt(front + 7, pan, 0)); i == 0 ? p.move(to: pt) : p.addLine(to: pt) }
                    for i in 0...24 { let pan = 1 - Double(i) / 12; p.addLine(to: CGPoint(x: cx + pan * hw(1), y: yAt(back, pan, 1))) }
                    p.closeSubpath()
                    ctx.fill(p, with: .color(blue.opacity(0.1 * e)))
                    ctx.stroke(p, with: .color(blue.opacity(0.35 * e)), style: StrokeStyle(lineWidth: 1, dash: [3, 3]))
                }
                let sx = half * (1 - m) * (0.3 + 0.7 * e), sp = sx / max(1, hw(0))
                for side in [-1.0, 1] {
                    let x = cx + side * sx, y = yAt(front, sp, 0) + (1 - e) * 14
                    ctx.stroke(Path(roundedRect: CGRect(x: x - sq / 2, y: y - sq / 2, width: sq, height: sq), cornerRadius: 4),
                               with: .color(line.opacity(0.85)), style: StrokeStyle(lineWidth: 1.5, dash: [4, 3]))
                    if side > 0 && !mono {
                        ctx.draw(Text("\(Int(angle.rounded()))°").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: x + sq / 2 + 4, y: y), anchor: .leading)
                    }
                }
                for (i, dot) in Self.dots.enumerated() {
                    let (pan, dd) = dot, p = pan * 0.92
                    let xo = cx + p * hw(dd), yo = yAt(front - 2 - dd * (depth - 8), p, dd), xi = cx + pan * 20, yi = front + 16 - dd * 6
                    let rr = (3 + Double(i % 3)) * (0.6 + 0.4 * e), x = xi + (xo - xi) * e, y = yi + (yo - yi) * e
                    ctx.fill(Path(ellipseIn: CGRect(x: x - rr, y: y - rr, width: 2 * rr, height: 2 * rr)), with: .color(blue.opacity(0.45 + Double(i % 4) * 0.12)))
                }
                let width = e < 0.05 ? "Between your ears" : mono ? "Centre" : "±\(Int(angle.rounded()))°"
                let stage = !on ? "off" : e < 0.05 ? "inside your head" : mono ? "one source, full depth" : e < 0.6 ? "opening up" : "wide and deep"
                ctx.draw(Text("Width").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: 0, y: 5), anchor: .leading)
                ctx.draw(Text(width).font(.system(size: 13, weight: .semibold)).foregroundColor(far && on ? .glow : on ? .ink : .soft), at: CGPoint(x: 0, y: 20), anchor: .leading)
                ctx.draw(Text("Stage").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: 300, y: 5), anchor: .trailing)
                ctx.draw(Text(stage).font(.system(size: 13, weight: .semibold)).foregroundColor(on ? .ink : .soft), at: CGPoint(x: 300, y: 20), anchor: .trailing)
            }
        }
        .aspectRatio(2, contentMode: .fit)
        .padding(.top, 10)
    }
}

// MARK: - The window

struct PlayerView: View {
    @ObservedObject var m: Model
    @ObservedObject var engine: AudioEngine
    @ObservedObject var parts: SystemParts
    @State private var presetName = ""
    @State private var pasted = ""
    @State private var showPresets = false
    @State private var showOutput = false
    @State private var showCustomize = false
    @AppStorage("toneOpen") private var toneOpen = true
    // Each effect card folds on its header; its round button alone turns it on or off.
    @AppStorage("bmOpen") private var bmOpen = true
    @AppStorage("harmOpen") private var harmOpen = true
    @AppStorage("xfOpen") private var xfOpen = true
    @State private var warnedLevel = false
    @State private var askLevel = false

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                if parts.state != .ok { installCard.padding(.bottom, 12) }
                toneTile
                    .animation(.easeInOut(duration: 0.25), value: m.toneOn)
                path.padding(.top, 12)
                section("Presets", peek: m.name, open: $showPresets) { presets }
                section("Customize", peek: "", open: $showCustomize) {
                    HStack { Text("Open at login"); Spacer(); BAESwitch(on: Binding(get: { m.openAtLogin }, set: { m.setOpenAtLogin($0) })) }.padding(.top, 10)
                }
            }
            .padding(.horizontal, 16).padding(.vertical, 14)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.bmOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.harmOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.xfOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: toneOpen)
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in parts.refresh() }
        .frame(minWidth: 560, idealWidth: 560, maxWidth: 640, minHeight: 760, idealHeight: 900)
        .background(Color.paper)
        .foregroundStyle(Color.ink)
        .font(.system(size: 13))
        .alert("Turn Tone off?", isPresented: $askLevel) {
            Button("Cancel", role: .cancel) {}
            Button("Turn off") { warnedLevel = true; m.toneOn = false }
        } message: { Text("Playback may get up to 14 dB louder: B-Mode lowers the level to make room for the bass. Turn your amp down first.") }
    }

    /// BAE's driver and service: install them (first launch), update them (a new BAE Player), or move
    /// the app to Applications first (opened from the DMG).
    private var installCard: some View {
        let (title, body): (String, String) = switch parts.state {
        case .notInApplications: ("Move BAE Player to Applications",
                                  "Drag it from the disk image to the Applications folder, then open it from there to finish installing.")
        case .newerInstalled: ("A newer BAE is installed",
                               "This copy of BAE Player is older than the BAE output and service on this Mac. Open the newer BAE Player, or download the latest, and delete this one.")
        case .outdated: ("Update BAE's driver and service",
                         "This BAE Player is newer than the BAE output on this Mac. Updating asks for your password; sound stops for a moment.")
        default: ("Install BAE's driver and service",
                  "BAE Player adds the BAE output to Sound settings and starts BAE's background service. It asks for your password once; sound stops for a moment.")
        }
        return VStack(alignment: .leading, spacing: 8) {
            Text(title).font(.system(size: 14, weight: .semibold))
            Text(body).foregroundStyle(Color.soft).fixedSize(horizontal: false, vertical: true)
            if parts.state != .notInApplications && parts.state != .newerInstalled {
                HStack(spacing: 10) {
                    Button(parts.state == .outdated ? "Update" : "Install") { parts.install() }
                        .buttonStyle(.borderedProminent).tint(.glow).disabled(parts.busy)
                    if parts.busy { ProgressView().controlSize(.small) }
                }.padding(.top, 2)
            }
            if let e = parts.error { Text(e).font(.system(size: 12)).foregroundStyle(Color.alarm) }
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 12).fill(Color.glow.opacity(0.12)))
        .overlay(RoundedRectangle(cornerRadius: 12).stroke(Color.glow.opacity(0.5)))
    }

    private var tileColor: Color {
        switch engine.state { case .paused: return .groove; default: return !m.toneOn ? .groove : m.anyEffect ? .glow : .tileBlue }
    }

    private var toneTile: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("Tone").font(.system(size: 14, weight: .semibold))
                Spacer()
                BAESwitch(on: Binding(get: { m.toneOn }, set: { on in
                    if !on && !warnedLevel && m.bmOn && m.bmDb > 0 { askLevel = true } else { m.toneOn = on }
                }), knob: tileColor)
            }
            if !engine.baeChosen {
                HStack(spacing: 8) {
                    Text("Choose BAE as your output to hear it.").font(.system(size: 12))
                    Button("Use BAE") { engine.chooseBAE() }.buttonStyle(.plain).underline()
                }
            }
        }
        .padding(.horizontal, 14).padding(.vertical, 12)
        .foregroundStyle(tileColor == .glow ? Color(red: 0.16, green: 0.07, blue: 0) : (tileColor == .groove ? Color.ink : .white))
        .background(RoundedRectangle(cornerRadius: 12).fill(tileColor))
    }

    private var sourceLit: Color? { engine.state == .playing ? .calm : nil }

    private var path: some View {
        ZStack(alignment: .topLeading) {
            Rectangle().fill(engine.state == .playing ? Color.calm : Color.groove).frame(width: 2).padding(.leading, 20).padding(.vertical, 28)
            VStack(alignment: .leading, spacing: 0) {
                PathCard(lit: sourceLit) {
                    HStack { Text("Apps on BAE · \(engine.rate > 0 ? khz(engine.rate) : "—")").fontWeight(.semibold); Spacer()
                        Text(stateText).font(.system(size: 12)).foregroundStyle(Color.soft) }
                }.padding(.top, -8)
                HStack {
                    Text("TONE").font(monoLabel).tracking(1.7).foregroundStyle(Color.soft)
                    Spacer()
                    Text(toneOpen ? "▾" : "▸").font(.system(size: 11)).foregroundStyle(Color.soft)
                }
                .padding(.leading, 40).padding(.trailing, 12).padding(.top, 12)
                .contentShape(Rectangle()).onTapGesture { toneOpen.toggle() }
                if toneOpen {
                    bmodeCard
                    harmonicsCard
                    crossfeedCard
                } else {
                    foldedTone
                }
                Text(engineNote).foregroundStyle(Color.soft).padding(.leading, 40).padding(.top, 8)
                PathCard(lit: sourceLit) {
                    VStack(alignment: .leading, spacing: 0) {
                        HStack {
                            Text("OUTPUT").font(monoLabel).tracking(1.7)
                            Spacer()
                            Text(receiverText).fontWeight(.semibold)
                            Text(showOutput ? "▾" : "▸").font(.system(size: 11)).foregroundStyle(Color.soft)
                        }.contentShape(Rectangle()).onTapGesture { showOutput.toggle() }
                        Knob(label: "Gain", value: $m.gain, range: -20...20, step: 0.5, format: { $0 == 0 ? "0 dB" : "\($0 > 0 ? "+" : "")\($0.formatted()) dB" },
                             tint: m.gain > 0 ? .asked : .calm, onChange: m.changed)
                        Picker("Sender", selection: Binding(get: { engine.sender["sender_mode"] as? String ?? "normal" },
                                                            set: { engine.setSenderMode($0) })) {
                            Text("Priority").tag("priority")
                            Text("Normal").tag("normal")
                            Text("Standby").tag("standby")
                        }.pickerStyle(.segmented).padding(.top, 10)
                        if m.gain > 0 && !m.guardOn {
                            Text("Above 0 dB with the peak guard off, it will clip.").font(.system(size: 12)).foregroundStyle(Color.asked).padding(.top, 4)
                        }
                        Picker("Output rate", selection: $engine.outTarget) {
                            Text("Same as source").tag(0)
                            Text(engine.dacRates.last.map { "Highest the DAC takes (\(khz(Float64($0))))" } ?? "Highest the DAC takes").tag(1)
                            ForEach(Array(Set(engine.dacRates + (engine.outTarget > 1000 ? [engine.outTarget] : []))).sorted(), id: \.self) { r in
                                Text(khz(Float64(r))).tag(r)
                            }
                            ForEach(0..<engine.dsdHow.count, id: \.self) { i in
                                let n = 64 << i, how = engine.dsdHow[i]
                                Text("DSD\(n)" + (how == 1 ? "" : how == 2 ? " (DoP)" : " (the DAC doesn't take it)")).tag(n)
                            }
                        }.padding(.top, 10)
                        Picker("Processing rate", selection: $engine.processing) {
                            Text("Same as output").tag(1)
                            Text("2× source").tag(2); Text("4× source").tag(4); Text("8× source").tag(8); Text("16× source").tag(16)
                        }.padding(.top, 10)
                        if (engine.outTarget != 0 || engine.processing > 1) && engine.rate > 0 {
                            Text(outRateNote).font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }
                        if let line = formatLine {
                            HStack(spacing: 10) {
                                Text("format").foregroundStyle(Color.soft)
                                Text(line).font(.system(size: 12, design: .monospaced))
                            }.font(.system(size: 12)).padding(.top, 6)
                        }
                        if engine.outTarget != 0 || engine.processing > 1 {
                            Picker("Upsampling filter", selection: $engine.filter) {
                                Text("Linear phase").tag(0); Text("Long linear phase").tag(1); Text("Minimum phase").tag(2)
                                Text("Sinc").tag(4)
                            }.padding(.top, 10)
                            Text([0: "Even ringing before and after sharp sounds; flat to 20 kHz.",
                                  1: "Steeper and longer: keeps more of the top octave, cleaner above it.",
                                  2: "No ringing before sharp sounds; all of it after, as in analogue filters.",
                                  4: "Near brick-wall: flat to 21.6 kHz (at 44.1 kHz), its images 150 dB down; the longest ringing."][engine.filter] ?? "")
                                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }
                        if engine.outTarget >= 64 && engine.outTarget <= 1024 {
                            Picker("DSD modulator", selection: $engine.modulator) {
                                Text("Standard (5th order)").tag(0); Text("Precision (7th order)").tag(1)
                            }.padding(.top, 10)
                            Text(engine.modulator == 0 ? "Noise pushed above the audio band from 0 Hz up."
                                                       : "Lower noise near 20 kHz: about 18 dB at DSD64; little difference from DSD256 up.")
                                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }
                        if m.toneOn && (m.harmOn || m.guardOn) {   // it changes nothing for the other effects
                            Picker("Harmonics oversampling", selection: Binding(get: { m.os }, set: { m.os = $0; m.changed() })) {
                                Text("Auto (\(engine.oversampling)x)").tag(255)
                                Text("Off").tag(0); Text("2x").tag(1); Text("4x").tag(2); Text("8x").tag(3); Text("16x").tag(4)
                            }.padding(.top, 10)
                            Text("Room above 20 kHz for the harmonics Harmonics and the peak guard create, so they don't fold back as aliasing. B-Mode, Crossfeed and Gain create none, so they don't need it.")
                                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }
                        if showOutput {
                            Text(pairingNote).foregroundStyle(Color.soft).padding(.top, 8)
                            receivers
                            Picker("Network", selection: $engine.iface) {
                                Text(engine.activeIface.isEmpty ? "Automatic" : "Automatic (\(engine.activeIface))").tag("auto")
                                ForEach(Array(Set(linkLocalInterfaces() + [engine.iface]).subtracting(["auto"])).sorted(), id: \.self) { Text($0).tag($0) }
                            }.padding(.top, 6)
                            Picker("Peak guard", selection: Binding(get: { m.guardOn }, set: { m.guardOn = $0; m.changed() })) {
                                Text("Intelligent (peak limiter)").tag(true); Text("Off").tag(false)
                            }.padding(.top, 10)
                            Text(m.guardOn ? "Holds peaks at −0.3 dBFS as they come, like a mastering limiter." : "Off: B-Mode and Harmonics can clip.")
                                .foregroundStyle(Color.soft).padding(.top, 6)
                        }
                    }
                }
            }
        }
    }

    private var stateText: String {
        switch engine.state {
        case .starting: return "starting"
        case .idle: return engine.baeChosen ? "idle" : "BAE isn't the chosen output"
        case .playing: return "playing"
        case .paused(let p):
            switch p {
            case .noService: return "BAE service not running"
            case .noDriver: return "BAE device not connected"
            }
        }
    }

    private func khz(_ r: Float64) -> String {
        r.truncatingRemainder(dividingBy: 1000) == 0 ? "\(Int(r / 1000)) kHz" : String(format: "%.1f kHz", r / 1000)
    }

    /// What the DAC gets, and why it may differ from what was asked.
    /// What happens to the music: upsampled for the effects (the processing rate, out), filtered down if
    /// that's above what's sent (the stage rate), then sent as PCM or DSD.
    private var outRateNote: String {
        let src = engine.rate, fxRate = engine.outRate > 0 ? engine.outRate : src
        let sent = engine.stageRate > 0 ? engine.stageRate : fxRate
        if engine.dacRates.isEmpty && engine.outTarget != 0 { return "Waiting for the receiver to say what the DAC takes." }
        let fx = m.toneOn && m.anyEffect
        let down = fx && fxRate > sent ? ", then filtered back down" : ""
        if engine.outKind != 0 {
            let dsd = "DSD\(engine.outDSD)" + (engine.outKind == 2 ? " (as DoP)" : "")
            let most = engine.outTarget > engine.outDSD ? " That's the highest DSD the DAC takes." : ""
            return fx ? "Your \(khz(src)) music is upsampled to \(khz(fxRate)) for the effects\(down), then sent to the DAC as \(dsd).\(most)"
                      : "Your \(khz(src)) music is sent to the DAC as \(dsd).\(most)"
        }
        if fx && fxRate > src {
            return "Your \(khz(src)) music is upsampled to \(khz(fxRate)) for the effects" + (fxRate > sent ? ", then filtered to \(khz(sent)) for the DAC." : ", then sent to the DAC at that rate.")
        }
        if sent <= src { return "Sent at \(khz(src)), as it is: the DAC takes nothing higher than your music, or not the rate chosen." }
        return "Your \(khz(src)) music is upsampled to \(khz(sent)) and sent to the DAC."
    }

    /// What goes on the wire, in eta-tui's words (its format_line): "DSD128 @ 5644800 Hz, native →
    /// DSD_U32_BE", "PCM @ 352800 Hz → S32_LE". Never "bit-perfect": BAE changes the audio.
    private var formatLine: String? {
        let wire = engine.sender["wire_format"] as? String ?? ""
        guard !wire.isEmpty, engine.state == .playing || engine.sender["state"] as? String == "STREAMING" else { return nil }
        if engine.outKind != 0 {
            let fam = engine.rate.truncatingRemainder(dividingBy: 44100) == 0 ? 44100 : 48000
            let hz = engine.outDSD * fam
            let name = fam == 44100 ? "DSD\(engine.outDSD)" : "DSD\(engine.outDSD) (48k)"
            return "\(name) @ \(hz) Hz, \(engine.outKind == 1 ? "native" : "DoP") → \(wire)"
        }
        let hz = Int(engine.stageRate > 0 ? engine.stageRate : engine.outRate > 0 ? engine.outRate : engine.rate)
        return "PCM @ \(hz) Hz → \(wire)"
    }

    /// The receiver, from the sender's status (ETA's status-socket "state" and "receiver").
    private var receiverText: String {
        let st = engine.sender["state"] as? String ?? ""
        let name = (engine.sender["receiver"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? "ETA receiver"
        if engine.sender["sender_mode"] as? String == "standby" { return "\(name) · standby" }
        switch st {
        case "STREAMING": return "\(name) · sending"
        case "READY", "PROBING", "OPENING", "CLOSING": return "\(name) · ready"
        case "": return "ETA receiver · starting"
        default: return "ETA receiver · looking"
        }
    }

    private struct Rx: Identifiable { let id: String; let name: String; let member: [String: Any]? }

    /// Who we play to now, in order (the first leads): the group's selections, or the one paired receiver.
    private var groupIDs: [String] {
        if let gr = engine.sender["group"] as? [[String: Any]] { return gr.compactMap { $0["select"] as? String } }
        // peers' "paired" id is the receiver's address; `group` matches a DEVICE_ID or name, so use "group"'s
        if let p = (engine.peers["group"] as? [[String: Any]])?.first, let id = p["id"] as? String { return [id] }
        return []
    }

    /// Receivers: the group's members (or the paired one), then the others heard.
    private var receiverRows: [Rx] {
        var rows: [Rx] = []
        if let gr = engine.sender["group"] as? [[String: Any]] {
            rows = gr.map { Rx(id: $0["select"] as? String ?? "", name: ($0["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? $0["select"] as? String ?? "", member: $0) }
        } else if let p = (engine.peers["group"] as? [[String: Any]])?.first, let id = p["id"] as? String {
            rows = [Rx(id: id, name: (p["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? id, member: nil)]
        }
        let have = Set(rows.map(\.id) + ((engine.sender["group"] as? [[String: Any]])?.compactMap { $0["id"] as? String } ?? []))
        for s in engine.peers["seen"] as? [[String: Any]] ?? [] {
            guard let id = s["id"] as? String, !have.contains(id) else { continue }
            rows.append(Rx(id: id, name: (s["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? id, member: nil))
        }
        return rows
    }

    /// A group member's role and sync, as ETA Player shows it.
    private func roleText(_ m: [String: Any]) -> String {
        let role = m["role"] as? String ?? ""
        var t = role == "leader" ? "leads" : role
        if role == "follower", let e = (m["sync_error_us"] as? NSNumber)?.doubleValue { t += String(format: " · %+.0f µs", e) }
        if let s = (m["slips"] as? NSNumber)?.intValue, s > 0 { t += " · \(s) slips" }
        if let err = m["last_error"] as? String { t += " · \(err)" }
        return t
    }

    /// ETA Player's Receivers list: tick receivers to play together (beta, the first ticked leads the clock);
    /// the first one's DACs under it (tick several to play them in sync); senders waiting to pair, with Allow.
    @ViewBuilder private var receivers: some View {
        let ids = groupIDs, rows = receiverRows
        let outs = (engine.sender["rx_outputs"] as? [[String: Any]] ?? []).compactMap { o -> (id: String, name: String, on: Bool, leads: Bool)? in
            guard let id = o["id"] as? String else { return nil }
            return (id, (o["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? id, o["current"] as? Bool == true, o["leader"] as? Bool == true)
        }
        let playing = outs.filter(\.on).sorted { $0.leads && !$1.leads }.map(\.id)
        Text("RECEIVERS").font(monoLabel).tracking(1.7).foregroundStyle(Color.soft).padding(.top, 12)
        if rows.isEmpty { Text("None heard yet.").foregroundStyle(Color.soft).padding(.top, 4) }
        ForEach(Array(rows.enumerated()), id: \.element.id) { i, r in
            let on = ids.contains(r.id)
            HStack {
                Toggle(r.name, isOn: Binding(get: { on }, set: { want in
                    engine.setGroup(want ? ids + [r.id] : ids.filter { $0 != r.id })
                })).disabled(on && ids.count == 1)   // always one receiver; unpair moves BAE to another
                Spacer()
                if let m = r.member, ids.count > 1 { Text(roleText(m)).font(.system(size: 12)).foregroundStyle(Color.soft) }
            }.padding(.top, 4)
            if i == 0 && on {
                ForEach(outs, id: \.id) { o in
                    HStack {
                        Toggle(o.name, isOn: Binding(get: { o.on }, set: { want in
                            engine.setOutputs(want ? playing + [o.id] : playing.filter { $0 != o.id })
                        })).disabled(o.on && playing.count == 1 || !o.on && playing.count >= 4)
                        Spacer()
                        if o.leads && playing.count > 1 { Text("leads").font(.system(size: 12)).foregroundStyle(Color.soft) }
                    }.padding(.leading, 20).padding(.top, 2)
                }
            }
        }
        if ids.count > 1 {
            Text("Playing together is beta: the first ticked leads the clock, the others hold its timing.")
                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
        }
        let waiting = engine.sender["rx_waiting"] as? [[String: Any]] ?? []
        if !waiting.isEmpty {
            Text("WAITING TO PAIR").font(monoLabel).tracking(1.7).foregroundStyle(Color.soft).padding(.top, 12)
            ForEach(waiting.indices, id: \.self) { i in
                let w = waiting[i], id = w["id"] as? String ?? ""
                HStack {
                    Text((w["name"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? id)
                    Spacer()
                    Button("Allow") { engine.allowPair(id) }
                }.padding(.top, 4)
            }
        }
    }

    private var pairingNote: String {
        let st = engine.sender["state"] as? String ?? ""
        if ["DISCOVERING", "FAULT", "", "RESTARTING"].contains(st) {
            return "BAE is its own ETA sender\(engine.activeIface.isEmpty ? "" : " on \(engine.activeIface)"). If the receiver already has a sender, pair BAE from the receiver: press p in eta-tui there."
        }
        return "BAE Player sends to the receiver as its own sender. The receiver plays the newest music, from BAE or from the Mac's ETA."
    }

    private var engineNote: String {
        switch engine.state {
        case .playing: return "Playing through BAE" + (engine.guardDB > 0.05 ? " · peak guard holding back \(String(format: "%.1f", engine.guardDB)) dB" : "")
        case .idle: return "Waiting for apps to play to BAE"
        case .paused(.noService): return parts.state == .ok ? "BAE's background service isn't running. Restart the Mac, or use Update above if it appears." : "BAE's background service isn't installed yet: see above."
        case .paused(.noDriver): return "The BAE device hasn't connected to baed. Reinstall eta-bae (make install)."
        default: return "Audio engine: " + stateText
        }
    }

    // MARK: Effects

    /// Folded Tone: each effect that's on is a card on the wire (popup.js .tone-mini); a click opens Tone.
    @ViewBuilder private var foldedTone: some View {
        let on: [(String, String)] = [
            m.bmOn ? ("B-Mode", "\(m.bmDb > 0 ? "+" : "")\(Int(m.bmDb)) dB at \(Int(m.bmHz)) Hz") : nil,
            m.harmOn ? ("Harmonics", modelName) : nil,
            m.xfOn ? ("Crossfeed", m.xfMode) : nil,
        ].compactMap { $0 }
        if on.isEmpty {
            PathCard(lit: nil, offWire: true, tapBubble: { toneOpen = true }) {
                Text("Tone").foregroundStyle(Color.soft).contentShape(Rectangle()).onTapGesture { toneOpen = true }
            }
        } else {
            ForEach(on, id: \.0) { item in
                PathCard(lit: .glow, tapBubble: { toneOpen = true }) {
                    HStack(spacing: 6) { Text(item.0); Text(item.1).font(.system(size: 11.5)).foregroundStyle(Color.soft); Spacer() }
                        .contentShape(Rectangle()).onTapGesture { toneOpen = true }
                }
            }
        }
    }

    /// An effect card's header: a click folds or unfolds the card (never turns the effect on or off:
    /// that's the round button's job alone).
    private func effectHeader(_ title: String, _ sub: String, _ on: Bool, open: Binding<Bool>) -> some View {
        HStack(spacing: 6) {
            Text(title).foregroundStyle(on ? Color.ink : Color.soft)
            if on && !sub.isEmpty { Text(sub).font(.system(size: 11.5)).foregroundStyle(Color.soft) }
            Spacer()
            Text(open.wrappedValue ? "▾" : "▸").font(.system(size: 11)).foregroundStyle(Color.soft)
        }
        .contentShape(Rectangle())
        .onTapGesture { withAnimation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3)) { open.wrappedValue.toggle() } }
    }

    private var bmodeCard: some View {
        PathCard(lit: m.bmOn ? .glow : nil, offWire: !m.bmOn, tapBubble: { m.bmOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("B-Mode", m.bmNotch ? "notch \(NotchGraph.db(m.nDb)) at \(NotchGraph.hz(m.nHz)), Q \(String(format: "%.1f", m.nQ))"
                                                 : "\(m.bmDb > 0 ? "+" : "")\(Int(m.bmDb)) dB at \(Int(m.bmHz)) Hz", m.bmOn, open: $bmOpen)
                if bmOpen {
                    Pills(items: [("shelf", "Shelf"), ("notch", "Notch")],
                          selection: Binding(get: { m.bmNotch ? "notch" : "shelf" }, set: { m.bmNotch = $0 == "notch" }), onChange: { m.changed() })
                        .padding(.top, 6).opacity(m.bmOn ? 1 : 0.5)
                }
                if bmOpen && m.bmNotch { notchControls.opacity(m.bmOn ? 1 : 0.5).transition(.opacity) }
                if bmOpen && !m.bmNotch {
                    VStack(alignment: .leading, spacing: 0) {
                        let preset = m.bmDb == 12 && [10.0, 20, 40].contains(m.bmHz) ? "\(Int(m.bmHz))" : ""
                        Pills(items: [("10", "10 Hz"), ("20", "20 Hz"), ("40", "40 Hz")],
                              selection: Binding(get: { preset }, set: { m.bmHz = Double($0) ?? 40; m.bmDb = 12 }), onChange: { m.changed() })
                        ShelfGraph(hz: $m.bmHz, db: $m.bmDb, on: true, onChange: m.changed)
                        Text("\(m.bmDb > 0 ? "+" : m.bmDb < 0 ? "\u{2212}" : "")\(Int(abs(m.bmDb))) dB at \(Int(m.bmHz)) Hz"
                             + (m.bmHz > 100 ? " · past the bass" : m.bmDb > 0 ? " · level \u{2212}\(Int(m.bmDb) + 2) dB" : m.bmDb < 0 ? " · bass cut" : " · flat"))
                            .font(.system(size: 14, weight: .semibold))
                            .foregroundStyle(m.bmHz > 100 ? Color.alarm : m.bmDb < 0 ? Color.asked : Color.calm).padding(.top, 4)
                    }.opacity(m.bmOn ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top)))
                }
            }
        }
    }

    /// B-Mode's notch: the graph (drag the point; the scroll wheel sets Q), gain, and frequency and Q
    /// to type in (Q's field takes the scroll wheel and ‹ › too).
    private var notchControls: some View {
        VStack(alignment: .leading, spacing: 0) {
            NotchGraph(hz: $m.nHz, db: $m.nDb, q: $m.nQ, onChange: m.changed).padding(.top, 8)
            Knob(label: "Gain", value: $m.nDb, range: -10...10, step: 0.5, format: { NotchGraph.db($0) },
                 tint: m.nDb > 0 ? .asked : .calm, onChange: m.changed)
            HStack(spacing: 14) {
                HStack(spacing: 6) {
                    Text("Frequency")
                    TextField("", value: Binding(get: { m.nHz }, set: { m.nHz = min(max(($0).rounded(), 10), 40000); m.changed() }),
                              format: .number.precision(.fractionLength(0)))
                        .frame(width: 70).multilineTextAlignment(.trailing)
                    Text("Hz").foregroundStyle(Color.soft)
                }
                Spacer()
                HStack(spacing: 6) {
                    Text("Q")
                    Button("‹") { m.nQ = NotchGraph.stepQ(m.nQ, -1); m.changed() }.buttonStyle(.plain)
                    TextField("", value: Binding(get: { m.nQ }, set: { m.nQ = min(max(($0 * 10).rounded() / 10, 0.1), 20); m.changed() }),
                              format: .number.precision(.fractionLength(1)))
                        .frame(width: 46).multilineTextAlignment(.center)
                    Button("›") { m.nQ = NotchGraph.stepQ(m.nQ, 1); m.changed() }.buttonStyle(.plain)
                }
                .onScrollWheel { d in m.nQ = NotchGraph.wheelQ(m.nQ, d); m.changed() }
                .help("Type a Q, use ‹ ›, or scroll over it")
            }.padding(.top, 10)
            Text(m.nDb < 0 ? "Cuts \(NotchGraph.db(-m.nDb)) at \(NotchGraph.hz(m.nHz)); a higher Q is narrower."
                 : m.nDb > 0 ? "Lifts \(NotchGraph.db(m.nDb)) at \(NotchGraph.hz(m.nHz)), with the level lowered as much first so it can't clip."
                 : "Flat: 0 dB does nothing.")
                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 6)
        }
    }

    private var modelName: String {
        (tubes + others + sats).first { $0.0 == m.model }?.1 ?? "Custom"
    }

    private var harmonicsCard: some View {
        PathCard(lit: m.harmOn ? .glow : nil, offWire: !m.harmOn, tapBubble: { m.harmOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Harmonics", modelName + (m.drive > 0 ? " · drive +\(m.drive.formatted()) dB" : ""), m.harmOn, open: $harmOpen)
                if harmOpen { VStack(alignment: .leading, spacing: 0) {
                    Picker("Model", selection: Binding(get: { m.model }, set: { m.pickModel($0) })) {
                        Section("Tubes") { ForEach(tubes, id: \.0) { Text($0.1).tag($0.0) } }
                        Section("Other") { ForEach(others, id: \.0) { Text($0.1).tag($0.0) } }
                        Section("Saturator") { ForEach(sats, id: \.0) { Text($0.1).tag($0.0) } }
                        Section("Your own") { Text("Custom").tag("custom") }
                    }.padding(.top, 10)
                    Knob(label: "Drive", value: $m.drive, range: 0...(m.isSaturator ? 24 : 5), step: 0.5, format: { "\($0.formatted()) dB" }, onChange: m.changed)
                    if m.isSaturator {
                        Knob(label: "High-pass", value: $m.hp, range: 60...1200, step: 10, format: { "\(Int($0)) Hz" }, onChange: m.changed)
                    }
                    Knob(label: "Mix", value: $m.mix, range: 0...100, step: 1, format: { "\(Int($0))%" }, onChange: m.changed)
                    if m.model == "custom" {
                        CustomBars(values: m.customValues, set: { m.setCustom($0, $1) })
                        Text("Drag the bars: dB added to the \((tubes + others).first { $0.0 == m.tubeBase }?.1 ?? "300B")'s harmonics, below the line flipped.")
                            .font(.system(size: 11.5)).foregroundStyle(Color.soft)
                    } else {
                        HarmonicBars(values: m.harmonics)
                    }
                    let total = sqrt(m.harmonics.reduce(0) { $0 + Double($1 * $1) })
                    let top = m.harmonics.firstIndex(of: m.harmonics.max() ?? 0) ?? 0
                    Text("Total harmonic \(String(format: "%.1f", total))%, mostly the \(["2nd", "3rd", "4th", "5th", "6th"][top]).")
                        .foregroundStyle(Color.calm).padding(.top, 6)
                }.opacity(m.harmOn ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top))) }
            }
        }
    }

    private var crossfeedCard: some View {
        PathCard(lit: m.xfOn ? .glow : nil, offWire: !m.xfOn, tapBubble: { m.xfOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Crossfeed", m.xfMode, m.xfOn, open: $xfOpen)
                if xfOpen { VStack(alignment: .leading, spacing: 0) {
                    Pills(items: feeds.map { ($0, $0.prefix(1).uppercased() + $0.dropFirst()) },
                          selection: Binding(get: { m.xfMode }, set: { m.pickFeed($0) }), onChange: {}, round: true)
                    if m.xfMode == "resistor" { ResistorDrawing(res: m.fres, src: m.fsrc, on: true) }
                    else { Stage(mode: m.xfMode, db: m.fdb, us: m.fus, hz: m.fhz, on: true) }
                    if m.xfMode != "mono" && m.xfMode != "resistor" {
                        Knob(label: "Amount", value: $m.fdb, range: 1...15, step: 0.5, format: { "\u{2212}\($0.formatted()) dB" }, onChange: m.feedMoved)
                        Knob(label: "Cutoff", value: $m.fhz, range: 300...2000, step: 10, format: { "\(Int($0)) Hz" }, onChange: m.feedMoved)
                        Knob(label: "Delay", value: $m.fus, range: 100...700, step: 10, format: { "\(Int($0)) µs" }, tint: m.fus > 630 ? .glow : .calm, onChange: m.feedMoved)
                        GeometryReader { g in   // ticks at their real places on the 100-700 µs slider
                            ForEach([(100.0, "100"), (280, "280"), (630, "630"), (700, "700")], id: \.0) { us, t in
                                Text(t).font(.system(size: 10)).foregroundStyle(us == 630 ? Color.asked : Color.soft)
                                    .position(x: min(max(10, (us - 100) / 600 * g.size.width), g.size.width - 10), y: 6)
                            }
                        }.frame(height: 14)
                    }
                    if m.xfMode == "resistor" {
                        Knob(label: "Resistor", value: $m.fres, range: 0...6, step: 1, format: { ohms[Int($0.rounded())] ?? "" }, onChange: m.changed)
                        Knob(label: "Source", value: $m.fsrc, range: -1...3, step: 1, format: { ohms[Int($0.rounded())] ?? "" }, onChange: m.changed)
                    }
                    Text("Crossfeed is on").foregroundStyle(Color.calm).padding(.top, 8)
                }.opacity(m.xfOn ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top))) }
            }
        }
    }

    // MARK: Sections below the path

    private func section<C: View>(_ title: String, peek: String, open: Binding<Bool>, @ViewBuilder content: () -> C) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                Text(title.uppercased()).font(monoLabel).tracking(1.7).foregroundStyle(Color.soft)
                Spacer()
                if !open.wrappedValue { Text(peek).fontWeight(.semibold) }
                Text(open.wrappedValue ? "▾" : "▸").font(.system(size: 11)).foregroundStyle(Color.soft)
            }.contentShape(Rectangle()).onTapGesture { open.wrappedValue.toggle() }
            if open.wrappedValue { content() }
        }
        .padding(.horizontal, 12).padding(.vertical, 10)
        .overlay(RoundedRectangle(cornerRadius: 12).stroke(Color.groove, lineWidth: 1))
        .padding(.top, 12)
    }

    private var presets: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                TextField("Name this sound", text: $presetName).textFieldStyle(.roundedBorder)
                Button("Save") { m.savePreset(presetName) }
            }.padding(.top, 8)
            HStack {
                TextField("Paste a BAE preset link", text: $pasted).textFieldStyle(.roundedBorder)
                Button("Apply") {
                    if pasted.trimmingCharacters(in: .whitespaces).isEmpty { m.note = "Paste a link first."; return }
                    if m.load(link: pasted) >= 0 { m.changed(); pasted = "" }
                }
            }.padding(.top, 6)
            if !m.note.isEmpty { Text(m.note).font(.system(size: 12)).foregroundStyle(Color.asked).padding(.top, 4) }
            ForEach(m.presets) { p in
                HStack(spacing: 6) {
                    Text(p.name).lineLimit(1)
                    Spacer()
                    Button("Use") { m.use(p) }
                    Button("Copy link") { NSPasteboard.general.clearContents(); NSPasteboard.general.setString(p.link, forType: .string) }
                    Button("Delete") { m.deletePreset(p) }
                }
                .buttonStyle(.bordered).controlSize(.small)
                .padding(.vertical, 6)
                .overlay(Rectangle().fill(Color.groove).frame(height: 1), alignment: .top)
            }.padding(.top, 8)
        }
    }
}

// MARK: - Menu bar

struct MenuContent: View {
    @ObservedObject var m: Model
    @ObservedObject var engine: AudioEngine
    @Environment(\.openWindow) private var openWindow
    var body: some View {
        Toggle("Tone", isOn: $m.toneOn)
        Text(engine.baeChosen ? "Output: BAE" : "Output: not BAE")
        Button(engine.baeChosen ? "Switch output to ETA" : "Switch output to BAE") { engine.baeChosen ? engine.chooseETA() : engine.chooseBAE() }
        Divider()
        Menu("Presets") { ForEach(m.presets) { p in Button(p.name) { m.use(p) } } }
        Button("Open BAE Player") { openWindow(id: "main"); NSApp.activate() }
        Button("Sound Settings…") { NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.Sound-Settings.extension")!) }
        Divider()
        Button("Quit BAE Player") { NSApp.terminate(nil) }
    }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate {
    @MainActor static var model: Model?
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        MainActor.assumeIsolated {
            guard let m = AppDelegate.model else { return .terminateNow }
            if m.engine.baeChosen {
                let a = NSAlert()
                a.messageText = "BAE will be silent until BAE Player runs"
                a.informativeText = "Switch your output to ETA before quitting?"
                a.addButton(withTitle: "Switch to ETA and Quit")
                a.addButton(withTitle: "Quit")
                a.addButton(withTitle: "Cancel")
                switch a.runModal() {
                case .alertFirstButtonReturn: m.engine.chooseETA()
                case .alertThirdButtonReturn: return .terminateCancel
                default: break
                }
            }
            m.engine.shutDown()
            return .terminateNow
        }
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }
}

@main
struct BAEPlayerApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) var delegate
    @StateObject private var m: Model = {
        let m = Model()
        AppDelegate.model = m
        return m
    }()
    @StateObject private var parts = SystemParts()

    var body: some Scene {
        Window("BAE Player", id: "main") {
            PlayerView(m: m, engine: m.engine, parts: parts)
        }
        .windowResizability(.contentSize)
        .commands {
            CommandGroup(after: .appInfo) {
                Button("Uninstall BAE…") { parts.uninstall() }.disabled(parts.busy)
            }
        }
        MenuBarExtra {
            MenuContent(m: m, engine: m.engine)
        } label: {
            Image(systemName: "waveform").foregroundStyle(m.toneOn && m.anyEffect && m.engine.state == .playing ? Color.glow : Color.primary)
        }
    }
}
