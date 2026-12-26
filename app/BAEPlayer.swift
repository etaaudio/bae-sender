// BAE Player: the BAE extension's popup, as a Mac window, driving eta-bae's engine.
// SPDX-License-Identifier: MPL-2.0
// Design: docs/designs/eta-bae.md, "Visual design" and item 13. Colours and layout follow
// bae/popup.html: ink, soft, groove, calm, asked, the signal-path wire. The colours are the icon's: blue (calm), green for what's on (glow), coral for a closer look (asked). The window is ETA Player's: one
// colour behind everything (paper), the receiver and the Tone bar floating over it as glass.
import AppKit
import Combine
import ServiceManagement
import SwiftUI
import UniformTypeIdentifiers

// MARK: - BAE's palette (app/BAEPlayer.icon's colours), light and dark

extension Color {
    static func bae(_ light: UInt32, _ dark: UInt32) -> Color {
        Color(nsColor: NSColor(name: nil) { a in
            let v = a.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? dark : light
            return NSColor(srgbRed: CGFloat(v >> 16 & 255) / 255, green: CGFloat(v >> 8 & 255) / 255, blue: CGFloat(v & 255) / 255, alpha: 1)
        })
    }
    static let paper = bae(0xedf1f8, 0x1c2029), card = bae(0xffffff, 0x2a303c), well = bae(0xe8edf6, 0x181c24), ink = bae(0x16181d, 0xf2f4f8), soft = bae(0x545b69, 0xaab2c1)
    static let groove = bae(0xd0d7e4, 0x465063), calm = bae(0x2a63d0, 0x7dadff), asked = bae(0xbd3f2a, 0xff9180)
    static let glow = bae(0x19b89a, 0x3fdcbb), tileBlue = bae(0x2f6fe0, 0x6fa4ff), alarm = bae(0xa80f45, 0xff86ab)
}

// MARK: - Settings model

struct Preset: Codable, Identifiable, Equatable { var name: String; var link: String; var id: String { name } }

let tubes: [(String, String)] = [("300b", "300B"), ("845", "845"), ("6sn7", "6SN7"), ("12au7", "12AU7")]
let others: [(String, String)] = [("tape", "Tape"), ("vinyl", "Vinyl")]
let sats: [(String, String)] = [("soft", "Soft"), ("hard", "Hard"), ("asym", "Asymmetric"), ("gentle", "Gentle")]
/// Convolution's settings, kept on this Mac: like Chrome's, they aren't in preset links. Channels: 0 as in the file, 1 left, 2 right, 3 swapped.
struct Conv: Codable, Equatable { var on = false, mix = 100.0, trim = 0.0, delay = 0.0, length = 100.0, channels = 0, norm = true }
/// A Saturator band's shapes, in bae_ffi.h's order (BAE_SHAPE_*).
let shapes = ["off"] + (sats + tubes + others).map(\.0)
struct SatBand: Equatable { var shape: String, drive: Double, mix: Double }
/// The stages by number (BAE_STAGE_*).
let stageNames = ["B-Mode", "Harmonics", "Saturator", "Crossfeed", "Convolution", "Gain", "Peak guard"]
/// Each model's drive and mix for 1% total harmonic at full level, worked out with the BAE extension's
/// own tubeHarmonics (popup.js HARMONICS_1PCT; keep the two in step).
let harmonics1pct: [String: (drive: Double, mix: Double)] = [
    "300b": (0, 40), "845": (0, 19), "6sn7": (0, 26), "12au7": (0, 30), "tape": (0, 34), "vinyl": (0, 39),
]
let feeds = ["light", "medium", "strong", "mono", "resistor", "custom"]
let feedCodes: [String: UInt8] = ["light": 1, "medium": 2, "strong": 3, "custom": 4, "mono": 5, "resistor": 6]

@MainActor
final class Model: ObservableObject {
    let engine = AudioEngine()

    var toneOn: Bool { get { engine.toneOn } set { objectWillChange.send(); engine.setTone(newValue) } }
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
    @Published var drive = 0.0
    @Published var mix = 100.0
    // The Saturator: bass, mid and treble, the two crossovers between them, and what goes through (0 stereo, 1 mid, 2 side)
    @Published var satOn = false
    @Published var bands = [SatBand(shape: "asym", drive: 6, mix: 100), SatBand(shape: "soft", drive: 3, mix: 100), SatBand(shape: "off", drive: 0, mix: 100)]
    @Published var xo = [250.0, 2500.0]
    @Published var through = 0
    @Published var order = Array(0..<7)
    @Published var xfOn = true
    @Published var xfMode = "light"
    @Published var fdb = 6.0
    @Published var fhz = 700.0
    @Published var fus = 280.0
    @Published var fres = 6.0
    @Published var fsrc = 0.0
    @Published var conv = (UserDefaults.standard.data(forKey: "conv").flatMap { try? JSONDecoder().decode(Conv.self, from: $0) }) ?? Conv()
    @Published var guardMode = 1   // 0 off, 1 limiter, 2 gain limit
    @Published var gain = UserDefaults.standard.double(forKey: "gain")
    @Published var name = "Default"
    @Published var presets: [Preset] = []
    @Published var note = ""
    @Published var harmonics: [Float] = [0, 0, 0, 0, 0]
    @Published var bandHarmonics = [[Float]](repeating: [0, 0, 0, 0, 0], count: 3)
    /// What an update changed in this Mac's sound, until it's been read.
    @Published var news = UserDefaults.standard.string(forKey: "news") { didSet { UserDefaults.standard.set(news, forKey: "news") } }
    @Published var openAtLogin = SMAppService.mainApp.status == .enabled

    private var toneMoved: AnyCancellable?
    private var pending: DispatchWorkItem?
    private let presetsURL: URL = {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("BAE Player")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("presets.json")
    }()

    init() {
        toneMoved = engine.$toneOn.removeDuplicates().sink { [weak self] _ in self?.objectWillChange.send() }
        let first = UserDefaults.standard.string(forKey: "current") == nil
        let saved = UserDefaults.standard.string(forKey: "current") ?? "https://bestaudioenhancer.com/p#v=1&n=Default&xf=light&bm=40&bdb=6"
        loadSaved(saved)
        if first { mix = harmonics1pct["300b"]!.mix }   // a fresh install's Harmonics start at 1%
        if let data = try? Data(contentsOf: presetsURL) {
            if let list = try? JSONDecoder().decode([Preset].self, from: data) { presets = list }
            else { try? FileManager.default.moveItem(at: presetsURL, to: presetsURL.appendingPathExtension("bad")) }
        }
        if presets.isEmpty { presets = [Preset(name: "Default", link: saved)] }
        changed()
    }

    var anyEffect: Bool { bmOn || harmOn || satOn || xfOn || conv.on }

    /// The sound this Mac had: one from 0.3.5 or before is upgraded, kept as it was too ("current-0.3.5"), and told about once.
    private func loadSaved(_ link: String) {
        var s = bae_settings(), did: UInt32 = 0
        guard bae_saved_parse(link, &s, &did) == 0 else { return }
        take(s)
        guard did != 0 else { return }
        UserDefaults.standard.set(link, forKey: "current-0.3.5")
        news = did & 2 != 0
            ? "Custom harmonics are gone, as in BAE for Chrome. Harmonics is off now: pick a tube to turn it back on."
            : "Your saturator has its own card now, the Saturator, with bass, mid and treble bands. It's set as close to your old sound as it goes"
              + (did & 4 != 0 ? ", but Drive now stops at +12 dB, which is gentler on your amp: yours was higher." : ".")
    }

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
        model = new
        let d = harmonics1pct[new]!
        drive = d.drive
        mix = d.mix
        changed()
    }

    /// Drags the nearer crossover: 10 Hz steps below 1 kHz, 100 Hz above, always an octave apart (popup.js dragXo).
    func setXo(_ i: Int, _ raw: Double) {
        let step = raw < 1000 ? 10.0 : 100.0, hz = (min(i == 0 ? 1000 : 10000, max(i == 0 ? 60 : 1000, raw)) / step).rounded() * step
        let v = i == 0 ? min(hz, (xo[1] / 20).rounded(.down) * 10) : max(hz, (xo[0] / 50).rounded(.up) * 100)
        if v != xo[i] { xo[i] = v; changed() }
    }

    func move(_ stage: Int, by d: Int) {
        guard let i = order.firstIndex(of: stage), order.indices.contains(i + d) else { return }
        order.swapAt(i, i + d)
        changed()
    }

    var settings: bae_settings {
        var s = bae_settings()
        bae_settings_default(&s)
        s.bmode = bmOn ? 1 : 0; s.bmode_hz = Float(bmHz); s.bmode_db = Float(bmDb)
        s.bell = bmNotch ? 1 : 0; s.bell_hz = Float(nHz); s.bell_db = Float(nDb); s.bell_q = Float(nQ)
        if harmOn {
            if let i = tubes.firstIndex(where: { $0.0 == model }) { s.harm_kind = 1; s.harm_index = UInt8(i) }
            else if let i = others.firstIndex(where: { $0.0 == model }) { s.harm_kind = 1; s.harm_index = UInt8(4 + i) }
        }
        s.drive_db = Float(drive); s.mix = Float(mix / 100)
        s.sat_on = satOn ? 1 : 0; s.sat_through = UInt8(through); s.xo = (Float(xo[0]), Float(xo[1]))
        let b = bands.map { UInt8(shapes.firstIndex(of: $0.shape) ?? 0) }
        s.band_shape = (b[0], b[1], b[2])
        s.band_drive = (Float(bands[0].drive), Float(bands[1].drive), Float(bands[2].drive))
        s.band_mix = (Float(bands[0].mix / 100), Float(bands[1].mix / 100), Float(bands[2].mix / 100))
        let o = order.map(UInt8.init)
        s.order = (o[0], o[1], o[2], o[3], o[4], o[5], o[6])
        s.feed = xfOn ? feedCodes[xfMode] ?? 1 : 0
        s.feed_db = Float(fdb); s.feed_hz = Float(fhz); s.feed_us = Float(fus); s.feed_res = Float(fres); s.feed_src = Float(fsrc)
        s.conv_on = conv.on ? 1 : 0; s.conv_channels = UInt8(conv.channels); s.conv_norm = conv.norm ? 1 : 0
        s.conv_mix = Float(conv.mix / 100); s.conv_trim = Float(conv.trim); s.conv_delay = Float(conv.delay); s.conv_length = Float(conv.length / 100)
        s.guard = UInt8(guardMode)
        s.gain_db = Float(gain)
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
        if r >= 0 { take(s) }
        return r
    }

    private func take(_ s: bae_settings) {
        bmOn = s.bmode == 1; bmHz = Double(s.bmode_hz); bmDb = Double(s.bmode_db)
        bmNotch = s.bell == 1; nHz = Double(s.bell_hz); nDb = Double(s.bell_db); nQ = Double(s.bell_q)
        harmOn = s.harm_kind != 0
        if harmOn { model = (tubes + others)[Int(s.harm_index)].0 }
        drive = Double(s.drive_db); mix = Double(s.mix * 100)
        satOn = s.sat_on == 1; through = Int(s.sat_through); xo = [Double(s.xo.0), Double(s.xo.1)]
        bands = [(s.band_shape.0, s.band_drive.0, s.band_mix.0), (s.band_shape.1, s.band_drive.1, s.band_mix.1), (s.band_shape.2, s.band_drive.2, s.band_mix.2)]
            .map { SatBand(shape: shapes[Int($0.0)], drive: Double($0.1), mix: Double(($0.2 * 100).rounded())) }
        order = [s.order.0, s.order.1, s.order.2, s.order.3, s.order.4, s.order.5, s.order.6].map(Int.init)
        xfOn = s.feed != 0
        if let m = feedCodes.first(where: { $0.value == s.feed })?.key { xfMode = m }
        fdb = Double(s.feed_db); fhz = Double(s.feed_hz); fus = Double(s.feed_us); fres = Double(s.feed_res); fsrc = Double(s.feed_src)
        guardMode = Int(s.guard)
        var s = s, nb = [CChar](repeating: 0, count: 256)
        bae_settings_get_name(&s, &nb, nb.count)
        name = String(cString: nb)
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
                UserDefaults.standard.set(try? JSONEncoder().encode(self.conv), forKey: "conv")
                DispatchQueue.global(qos: .userInitiated).async {
                    var s = s
                    var h: (Float, Float, Float, Float, Float) = (0, 0, 0, 0, 0)
                    withUnsafeMutablePointer(to: &h) { $0.withMemoryRebound(to: Float.self, capacity: 5) { bae_harmonics_percent(&s, $0) } }
                    let each = (0..<3).map { b in [Float](unsafeUninitializedCapacity: 5) { p, n in n = bae_band_percent(&s, UInt32(b), p.baseAddress!) == 0 ? 5 : 0 } }
                    DispatchQueue.main.async { self.harmonics = [h.0, h.1, h.2, h.3, h.4]; self.bandHarmonics = each }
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

/// ▸ and ▾, turning.
struct Fold: View {
    let open: Bool
    var body: some View {
        Image(systemName: "chevron.right").font(.system(size: 10, weight: .semibold)).foregroundStyle(Color.soft).rotationEffect(.degrees(open ? 90 : 0)).accessibilityHidden(true)
    }
}

/// A card's shape: a light sheet with light on its edge, as glass has; lit in its effect's colour.
struct Sheet: ViewModifier {
    var lit: Color?
    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: 20, style: .continuous)
        content.background(Color.card, in: shape)
            .overlay {
                Group {
                    if let lit { shape.strokeBorder(lit, lineWidth: 1.5) }
                    else { shape.strokeBorder(LinearGradient(colors: [.white.opacity(0.35), .white.opacity(0.06)], startPoint: .top, endPoint: .bottom)) }
                }.allowsHitTesting(false)
            }
    }
}

/// BAE's own rows in ETA's panel, under Details for Experts: the receiver with its update, and whether BAE may change settings.
struct ExpertRow: View {
    @ObservedObject var engine: AudioEngine
    let name: String, caption: String, toggle: AnyView
    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            CheckUpdate(p: engine, name: name, caption: caption, toggle: toggle)
            HStack {
                VStack(alignment: .leading, spacing: 1) {
                    Text("Fix dropouts automatically")
                    Text(engine.fixes ? "BAE changes settings when the sound keeps dropping out" : "BAE only suggests; your settings stay")
                        .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 8)
                Toggle("Fix dropouts automatically", isOn: $engine.fixes).labelsHidden().toggleStyle(.switch).controlSize(.mini)
            }
        }
    }
}

/// The Mac's glass buttons, where it has them.
struct GlassButtons: ViewModifier {
    var prominent = false
    func body(content: Content) -> some View {
        if #available(macOS 26, *) {
            if prominent { content.buttonStyle(.glassProminent).buttonBorderShape(.capsule) } else { content.buttonStyle(.glass).buttonBorderShape(.capsule) }
        } else if prominent { content.buttonStyle(.borderedProminent) } else { content }
    }
}

/// A field to type in: a hollow in the card, ringed while it is typed in.
struct Field: ViewModifier {
    @FocusState private var typing: Bool
    func body(content: Content) -> some View {
        content.textFieldStyle(.plain).focused($typing).padding(.horizontal, 9).padding(.vertical, 4)
            .background(Color.well, in: Capsule())
            .overlay { Capsule().strokeBorder(typing ? Color.calm : Color.groove, lineWidth: typing ? 2 : 1).allowsHitTesting(false) }
    }
}

/// A menu of choices: its name at the left, what is chosen on glass at the right.
struct Choose<T: Hashable>: View {
    let label: String
    let groups: [(String, [(T, String)])]   // a heading, or "", and its choices
    @Binding var selection: T
    var bare = false   // without its name
    private var now: String { groups.flatMap(\.1).first { $0.0 == selection }?.1 ?? "" }
    var body: some View {
        HStack {
            if !bare { Text(label); Spacer(minLength: 8) }
            Menu {
                Picker(label, selection: $selection) {
                    ForEach(groups.indices, id: \.self) { g in
                        if groups[g].0.isEmpty { rows(g) } else { Section(groups[g].0) { rows(g) } }
                    }
                }.pickerStyle(.inline).labelsHidden()
            } label: {
                HStack(spacing: 6) { Text(now).lineLimit(1); Image(systemName: "chevron.up.chevron.down").font(.system(size: 9, weight: .semibold)).foregroundStyle(Color.soft) }
                    .padding(.horizontal, 12).padding(.vertical, 5).contentShape(Capsule()).modifier(Glass(shape: Capsule()))
            }.menuStyle(.button).buttonStyle(.plain).menuIndicator(.hidden).fixedSize(horizontal: !bare, vertical: true).accessibilityLabel(label).accessibilityValue(now)
        }
    }
    private func rows(_ g: Int) -> some View { ForEach(groups[g].1, id: \.0) { Text($0.1).tag($0.0) } }
}

/// A graph's handle: a glass bead with its colour in the middle. The graph under it takes the mouse.
struct Bead: View {
    let color: Color
    var size: CGFloat = 24, held = false
    var body: some View {
        Circle().fill(color).frame(width: size * 0.42, height: size * 0.42).frame(width: size, height: size).modifier(Glass(shape: Circle()))
            .scaleEffect(held ? 1.2 : 1).animation(.spring(response: 0.25, dampingFraction: 0.7), value: held)
            .allowsHitTesting(false).accessibilityHidden(true)
    }
}

extension GraphicsContext {
    /// The hollow a graph lies in.
    func well(_ r: CGRect) { fill(Path(roundedRect: r, cornerRadius: 10, style: .continuous), with: .color(.well)) }
    /// A curve, with its light under it.
    func curve(_ p: Path, _ c: Color, _ w: CGFloat = 2.5) {
        drawLayer { l in
            l.addFilter(.shadow(color: c.opacity(0.4), radius: 3, y: 1.5))
            l.stroke(p, with: .color(c), style: StrokeStyle(lineWidth: w, lineCap: .round, lineJoin: .round))
        }
    }
    /// The colour between a curve and `base`, fading towards it from both sides.
    func shade(_ p: Path, from x0: CGFloat, to x1: CGFloat, base: CGFloat, top: CGFloat, bottom: CGFloat, _ c: Color, _ o: Double = 0.35) {
        var f = p
        f.addLine(to: CGPoint(x: x1, y: base)); f.addLine(to: CGPoint(x: x0, y: base)); f.closeSubpath()
        let mid = (base - top) / (bottom - top)
        fill(f, with: .linearGradient(Gradient(stops: [.init(color: c.opacity(o), location: 0), .init(color: c.opacity(0.04), location: mid), .init(color: c.opacity(o), location: 1)]),
                                      startPoint: CGPoint(x: 0, y: top), endPoint: CGPoint(x: 0, y: bottom)))
    }
    /// A bar of coloured glass.
    func bar(_ r: CGRect, _ c: Color) {
        let p = Path(roundedRect: r, cornerRadius: min(7, r.height / 2), style: .continuous)
        fill(p, with: .linearGradient(Gradient(colors: [c, c.opacity(0.6)]), startPoint: r.origin, endPoint: CGPoint(x: r.minX, y: r.maxY)))
        if r.height > 6 { stroke(Path(roundedRect: r.insetBy(dx: 0.5, dy: 0.5), cornerRadius: min(6.5, r.height / 2), style: .continuous), with: .linearGradient(Gradient(colors: [.white.opacity(0.6), .white.opacity(0.05)]), startPoint: r.origin, endPoint: CGPoint(x: r.minX, y: r.maxY))) }
    }
}

struct Knob: View {
    let label: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    let step: Double
    let format: (Double) -> String
    var tint: Color = .calm
    var unit: String?   // given: the value can be typed too
    let onChange: () -> Void
    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: 4) {
                Text(label).foregroundStyle(Color.ink)
                Spacer()
                if let unit {
                    TextField("", value: Binding(get: { value }, set: { v in
                        let n = min(max((v / step).rounded() * step, range.lowerBound), range.upperBound)
                        if n != value { value = n; onChange() }
                    }), format: .number.precision(.fractionLength(0...1)))
                        .frame(width: 34).multilineTextAlignment(.trailing).modifier(Field()).accessibilityLabel(label)
                    Text(unit).foregroundStyle(Color.soft)
                } else { Text(format(value)).foregroundStyle(Color.soft).monospacedDigit() }
            }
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
    @Namespace private var space
    @Environment(\.accessibilityReduceMotion) private var still
    var body: some View {
        ViewThatFits(in: .horizontal) {   // one trough with a glass knob; loose pills where they need more than a line
            HStack(spacing: 0) { ForEach(items, id: \.0) { pill($0.0, $0.1, loose: false) } }.padding(3).background(Color.well, in: Capsule())
            FlowRow(spacing: 5) { ForEach(items, id: \.0) { pill($0.0, $0.1, loose: true) } }
        }.animation(still ? nil : .spring(response: 0.3, dampingFraction: 0.8), value: selection).padding(.top, 10)
    }
    private func pill(_ key: String, _ title: String, loose: Bool) -> some View {
        let on = selection == key
        return Button { selection = key; onChange() } label: {
            Text(title).font(.system(size: 12, weight: on ? .semibold : .regular)).foregroundStyle(on ? Color.calm : Color.ink).fixedSize()
                .padding(.horizontal, 13).padding(.vertical, 5).contentShape(Capsule())
                .background {
                    if on { Capsule().fill(.clear).modifier(Glass(shape: Capsule())).matchedGeometryEffect(id: loose, in: space) }
                    else if loose { Capsule().fill(Color.groove.opacity(0.5)) }
                }
        }.buttonStyle(.plain).accessibilityAddTraits(on ? .isSelected : [])
    }
}

extension View {
    /// Dimmed, with why, while a choice would change nothing: still there to see.
    @ViewBuilder func unused(_ off: Bool, _ why: String) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            self.disabled(off).opacity(off ? 0.45 : 1)
            if off { Text(why).font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4) }
        }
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
            Circle().fill(lit ?? Color.card).frame(width: 16, height: 16)
                .overlay(Circle().strokeBorder(lit == nil ? AnyShapeStyle(Color.soft.opacity(0.5)) : AnyShapeStyle(LinearGradient(colors: [.white.opacity(0.8), .white.opacity(0.1)], startPoint: .top, endPoint: .bottom)), lineWidth: 1.5))
                .shadow(color: (lit ?? .clear).opacity(0.6), radius: 4, y: 1)
                .padding(12)
                .contentShape(Circle())
                .onTapGesture { tapBubble?() }
        }
        .modifier(Sheet(lit: lit))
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
                        c.stroke(p, with: .color(Color.groove.opacity(0.6)), lineWidth: 1)
                    }
                    var z = Path(); z.move(to: CGPoint(x: 0, y: y(0))); z.addLine(to: CGPoint(x: w, y: y(0)))
                    c.stroke(z, with: .color(Color.soft.opacity(0.4)), lineWidth: 1)
                    var curve = Path()
                    for i in 0...240 {
                        let f = Self.lo * pow(Self.hi / Self.lo, Double(i) / 240)
                        let pt = CGPoint(x: x(f), y: y(Self.gain(f, hz, db, q)))
                        if i == 0 { curve.move(to: pt) } else { curve.addLine(to: pt) }
                    }
                    c.shade(curve, from: 0, to: w, base: y(0), top: 0, bottom: h, .calm)
                    c.curve(curve, .calm)
                }
                ForEach([(100.0, "100"), (1000, "1k"), (10000, "10k")], id: \.0) { f, t in
                    Text(t).font(.system(size: 10)).foregroundStyle(Color.soft).position(x: x(f), y: h - 7)
                }
                Bead(color: .calm).position(x: x(hz), y: y(db))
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
        .background(Color.well, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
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

/// popup.js drawBeef: 5 Hz-1 kHz, -15..+15 dB, the three presets as thin curves (click to pick),
/// yours in colour, a bead to drag, and lenses on the axes to drag (frequency below, amount at left).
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
            let k = geo.size.width / 302, x = Self.gx(hz), y = Self.gy(db)
            ZStack(alignment: .topLeading) {
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
                func line(_ a: CGPoint, _ b: CGPoint, _ c: Color, _ w: CGFloat = 1, dash: [CGFloat] = [], opacity: Double = 1) {
                    var p = Path(); p.move(to: a); p.addLine(to: b)
                    ctx.stroke(p, with: .color(c.opacity(opacity)), style: StrokeStyle(lineWidth: w, dash: dash))
                }
                func label(_ t: String, _ at: CGPoint, _ o: Double) { ctx.draw(Text(t).font(.system(size: 12)).foregroundColor(.soft.opacity(o)), at: at) }
                let fade = { (d: Double, near: Double, far: Double) in d < near ? 0 : min(1, d / far) }
                ctx.well(CGRect(x: Self.x0, y: Self.yt, width: Self.x1 - Self.x0, height: Self.yb - Self.yt))
                for f in [10.0, 20, 40, 100, 200, 500, 1000] {
                    if f > 50, f < 1000 { line(CGPoint(x: Self.gx(f), y: Self.yt), CGPoint(x: Self.gx(f), y: Self.yb), .groove, 0.7, opacity: 0.6) }
                    label(f >= 1000 ? "1k" : "\(Int(f))", CGPoint(x: Self.gx(f), y: Self.ly), fade(abs(Self.gx(f) - x), 30, 60))
                }
                for d in [-12.0, -6, 0, 6, 12] {
                    line(CGPoint(x: Self.x0, y: Self.gy(d)), CGPoint(x: Self.x1, y: Self.gy(d)), d == 0 ? .soft : .groove, 0.7, opacity: d == 0 ? 0.5 : 0.6)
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
                for p in Self.presets where custom || p != hz { ctx.stroke(curve(p, 12), with: .color(.soft.opacity(0.3)), lineWidth: 1.2) }
                let own = curve(hz, db)
                ctx.shade(own, from: Self.x0, to: Self.x1, base: Self.gy(0), top: Self.yt, bottom: Self.yb, accent)
                ctx.curve(own, accent)
                line(CGPoint(x: x, y: y), CGPoint(x: x, y: Self.ly - 17), accent, opacity: 0.35)
                line(CGPoint(x: Self.lx + 17, y: y), CGPoint(x: x, y: y), accent, opacity: 0.35)
            }
            Bead(color: accent, size: 15 * k, held: drag == "dot").position(x: x * k, y: y * k)
            lens("\(Int(hz))", "Hz", k, drag == "hz").position(x: x * k, y: Self.ly * k)
            lens(db == 0 ? "0" : String(format: "%+.0f", db).replacingOccurrences(of: "-", with: "\u{2212}"), "dB", k, drag == "db").position(x: Self.lx * k, y: y * k)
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

    /// A value on its axis, under a glass lens: drag it.
    private func lens(_ v: String, _ unit: String, _ k: CGFloat, _ held: Bool) -> some View {
        VStack(spacing: -k) {
            Text(v).font(.system(size: 13 * k, weight: .semibold)).foregroundStyle(accent)
            Text(unit).font(.system(size: 7.5 * k)).foregroundStyle(Color.soft)
        }.frame(width: 34 * k, height: 34 * k).modifier(Glass(shape: Circle()))
            .scaleEffect(held ? 1.1 : 1).animation(.spring(response: 0.25, dampingFraction: 0.7), value: held).allowsHitTesting(false)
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
            let k = geo.size.width / 300, r = res, o = src, db = -20 * log10(1 + pow(10, r - o))
            ZStack(alignment: .topLeading) {
            Canvas { ctx, _ in
                ctx.scaleBy(x: k, y: k)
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
                    let box = Path(roundedRect: CGRect(x: xl, y: y - 5, width: 22, height: 10), cornerRadius: 5)
                    ctx.fill(box, with: .color(.card)); ctx.stroke(box, with: .color(.soft))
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
                ctx.well(CGRect(x: gx0, y: gy0, width: gx1 - gx0, height: gy1 - gy0))
                for d in [0.0, -40, -80, -120] {
                    if d < 0 { line(gx0, Y(d), gx1, Y(d), .groove, 0.7, opacity: 0.6) }
                    text(d == 0 ? "0" : "\u{2212}\(Int(-d))", gx0 - 4, Y(d), size: 8, anchor: .trailing)
                }
                for v in [0, 2, 4, 6] { text(ohms[v] ?? "", X(Double(v)), gy1 + 9, size: 8, anchor: v == 6 ? .trailing : .center) }
                ctx.fill(Path(roundedRect: CGRect(x: gx0, y: Y(0), width: gx1 - gx0, height: Y(-12) - Y(0)), cornerRadius: 3), with: .color(blue.opacity(0.12)))
                text("crossfeed range", gx1 - 2, Y(-6), size: 8, color: blue, anchor: .trailing)
                var c = Path()
                for i in 0...60 {
                    let pt = CGPoint(x: X(Double(i) / 10), y: Y(-20 * log10(1 + pow(10, Double(i) / 10 - o))))
                    i == 0 ? c.move(to: pt) : c.addLine(to: pt)
                }
                ctx.curve(c, blue, 2)
                line(X(r), gy0, X(r), gy1, blue, opacity: 0.35)
            }
            Bead(color: on ? .calm : .soft, size: 13 * k).position(x: (26 + r / 6 * 270) * k, y: (104 + min(1, -db / 140) * 72) * k)   // X(r), Y(db)
            }
        }
        .aspectRatio(300.0 / 190.0, contentMode: .fit)
        .padding(.top, 10)
        .accessibilityLabel("Resistor crossfeed: \(ohms[Int(res)] ?? "") from a \(ohms[Int(src)] ?? "") source")
    }
}

/// The Saturator's colours: bass red to orange, mid yellow to green, treble blue to purple (popup.js SAT_COLOURS).
let satColours: [[UInt32]] = [[0xE24B4A, 0xE5573C, 0xE8662F, 0xEB7826, 0xEF8A22], [0xE8C22E, 0xCDC42E, 0xB8C232, 0x8DBB3E, 0x639922],
                              [0x378ADD, 0x4F80DC, 0x6A78DA, 0x7B6FD8, 0x8A5FD6]]
func hzText(_ hz: Double) -> String { hz < 1000 ? "\(Int(hz)) Hz" : (hz / 1000).formatted(.number.precision(.fractionLength(0...1))) + " kHz" }

/// popup.js drawSat: what each band takes, 20 Hz to 20 kHz; drag either handle to move where they meet.
struct CrossoverGraph: View {
    @ObservedObject var m: Model
    @State private var drag = -1
    static let h = 96.0
    /// [bass, mid, treble] at hz in dB, from the same Butterworth filters dsp.rs runs; the mid is what they leave.
    static func bands(_ xo: [Double], _ hz: Double) -> [Double] {
        func f(_ fc: Double, _ high: Bool) -> (Double, Double) {
            let w = hz / fc, re = 1 - w * w, im = 2.0.squareRoot() * w, d = re * re + im * im, n = high ? -w * w : 1
            return (n * re / d, -n * im / d)
        }
        let l = f(xo[0], false), t = f(xo[1], true)
        return [l, (1 - l.0 - t.0, -l.1 - t.1), t].map { 20 * log10(max(hypot($0.0, $0.1), 1e-6)) }
    }
    var body: some View {
        GeometryReader { geo in
            let w = geo.size.width
            let x = { (hz: Double) in log10(hz / 20) / 3 * w }, y = { (db: Double) in (6 - min(6, max(-30, db))) / 36 * Self.h }
            ZStack(alignment: .topLeading) {
            Canvas { ctx, _ in
                func line(_ a: CGPoint, _ b: CGPoint) { var p = Path(); p.move(to: a); p.addLine(to: b); ctx.stroke(p, with: .color(.groove.opacity(0.6))) }
                ctx.well(CGRect(x: 0, y: 0, width: w, height: Self.h))
                for hz in [100.0, 1000, 10000] {
                    line(CGPoint(x: x(hz), y: 0), CGPoint(x: x(hz), y: Self.h))
                    ctx.draw(Text(hzText(hz)).font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: x(hz), y: Self.h + 9))
                }
                line(CGPoint(x: 0, y: y(0)), CGPoint(x: w, y: y(0)))
                let at = stride(from: 0, through: w, by: 3).map { ($0, Self.bands(m.xo, 20 * pow(10, $0 / w * 3))) }
                for b in 0..<3 {
                    let off = m.bands[b].shape == "off", c = Color.bae(satColours[b][2], satColours[b][2])
                    var top = Path()
                    for (i, p) in at.enumerated() { let q = CGPoint(x: p.0, y: y(p.1[b])); i == 0 ? top.move(to: q) : top.addLine(to: q) }
                    var plot = ctx
                    plot.clip(to: Path(roundedRect: CGRect(x: 0, y: 0, width: w, height: Self.h), cornerRadius: 10, style: .continuous))
                    plot.shade(top, from: 0, to: w, base: Self.h, top: 0, bottom: Self.h, c, off ? 0.1 : 0.45)
                    if off { plot.stroke(top, with: .color(c.opacity(0.45)), style: StrokeStyle(lineWidth: 1.5, dash: [3, 3])) } else { plot.curve(top, c, 2) }
                }
            }
            ForEach(0..<2, id: \.self) { Bead(color: .calm, size: 22, held: drag == $0).position(x: x(m.xo[$0]), y: y(-3)) }
            }
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { g in
                    if drag < 0 { drag = abs(g.startLocation.x - x(m.xo[0])) <= abs(g.startLocation.x - x(m.xo[1])) ? 0 : 1 }
                    m.setXo(drag, 20 * pow(10, g.location.x / w * 3))
                }
                .onEnded { _ in drag = -1 })
        }
        .frame(height: Self.h + 18).padding(.top, 10)
        .accessibilityLabel("Bass below \(hzText(m.xo[0])), treble above \(hzText(m.xo[1]))")
    }
}

struct HarmonicBars: View {
    let values: [Float]
    var body: some View {
        Canvas { ctx, size in
            let left: CGFloat = 50, h = size.height - 30, top: CGFloat = 14
            func lg(_ v: Double) -> CGFloat { CGFloat(max(0, (log10(max(v, 0.001)) + 3) / 5)) }
            ctx.well(CGRect(x: left, y: top, width: size.width - left, height: h))
            for t in [100.0, 10, 1, 0.1, 0.01, 0.001] {
                let yy = top + h - lg(t) * h
                var p = Path(); p.move(to: CGPoint(x: left, y: yy)); p.addLine(to: CGPoint(x: size.width, y: yy))
                if t < 100, t > 0.001 { ctx.stroke(p, with: .color(.groove.opacity(0.6))) }
                ctx.draw(Text("\(t.formatted())%").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: left - 22, y: yy))
            }
            let bw = (size.width - left - 20) / 5
            for (i, v) in values.enumerated() {
                let bh = lg(Double(v)) * h, xx = left + 12 + CGFloat(i) * bw
                ctx.bar(CGRect(x: xx, y: top + h - bh, width: bw - 14, height: bh), i % 2 == 0 ? .calm : .glow)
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
                let blue: Color = on ? .calm : .soft, line: Color = far && on ? .asked : blue
                if e > 0.02 {
                    var p = Path()
                    for i in 0...24 { let pan = -1 + Double(i) / 12; let pt = CGPoint(x: cx + pan * hw(0), y: yAt(front + 7, pan, 0)); i == 0 ? p.move(to: pt) : p.addLine(to: pt) }
                    for i in 0...24 { let pan = 1 - Double(i) / 12; p.addLine(to: CGPoint(x: cx + pan * hw(1), y: yAt(back, pan, 1))) }
                    p.closeSubpath()
                    ctx.fill(p, with: .linearGradient(Gradient(colors: [blue.opacity(0.06 * e), blue.opacity(0.28 * e)]), startPoint: CGPoint(x: 0, y: back - bow), endPoint: CGPoint(x: 0, y: front)))
                    ctx.stroke(p, with: .linearGradient(Gradient(colors: [.white.opacity(0.7 * e), blue.opacity(0.3 * e)]), startPoint: CGPoint(x: 0, y: back - bow), endPoint: CGPoint(x: 0, y: front)), lineWidth: 1)
                }
                let sx = half * (1 - m) * (0.3 + 0.7 * e), sp = sx / max(1, hw(0))
                for side in [-1.0, 1] {
                    let x = cx + side * sx, y = yAt(front, sp, 0) + (1 - e) * 14
                    let box = Path(roundedRect: CGRect(x: x - sq / 2, y: y - sq / 2, width: sq, height: sq), cornerRadius: 6, style: .continuous)
                    ctx.fill(box, with: .color(line.opacity(0.25)))
                    ctx.stroke(box, with: .linearGradient(Gradient(colors: [.white.opacity(0.8), line]), startPoint: CGPoint(x: x, y: y - sq / 2), endPoint: CGPoint(x: x, y: y + sq / 2)), lineWidth: 1.2)
                    if side > 0 && !mono {
                        ctx.draw(Text("\(Int(angle.rounded()))°").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: x + sq / 2 + 4, y: y), anchor: .leading)
                    }
                }
                for (i, dot) in Self.dots.enumerated() {
                    let (pan, dd) = dot, p = pan * 0.92
                    let xo = cx + p * hw(dd), yo = yAt(front - 2 - dd * (depth - 8), p, dd), xi = cx + pan * 20, yi = front + 16 - dd * 6
                    let rr = (3 + Double(i % 3)) * (0.6 + 0.4 * e), x = xi + (xo - xi) * e, y = yi + (yo - yi) * e
                    ctx.fill(Path(ellipseIn: CGRect(x: x - rr, y: y - rr, width: 2 * rr, height: 2 * rr)),
                             with: .radialGradient(Gradient(colors: [.white.opacity(0.75), blue.opacity(0.5 + Double(i % 4) * 0.12)]), center: CGPoint(x: x - rr * 0.35, y: y - rr * 0.4), startRadius: 0, endRadius: rr * 1.1))
                }
                let width = e < 0.05 ? "Between your ears" : mono ? "Centre" : "±\(Int(angle.rounded()))°"
                let stage = !on ? "off" : e < 0.05 ? "inside your head" : mono ? "one source, full depth" : e < 0.6 ? "opening up" : "wide and deep"
                ctx.draw(Text("Width").font(.system(size: 10)).foregroundColor(.soft), at: CGPoint(x: 0, y: 5), anchor: .leading)
                ctx.draw(Text(width).font(.system(size: 13, weight: .semibold)).foregroundColor(far && on ? .asked : on ? .ink : .soft), at: CGPoint(x: 0, y: 20), anchor: .leading)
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
    @State private var showPresets = true
    @State private var showCustomize = true
    @State private var showOrder = false
    @AppStorage("toneOpen") private var toneOpen = true
    // Each effect card folds on its header; its round button alone turns it on or off.
    @AppStorage("bmOpen") private var bmOpen = true
    @AppStorage("harmOpen") private var harmOpen = true
    @AppStorage("satOpen") private var satOpen = true
    @AppStorage("xfOpen") private var xfOpen = true
    @AppStorage("convOpen") private var convOpen = false
    @State private var warnedLevel = false
    @State private var askLevel = false
    @State private var askUnpair = false
    @State private var updating = false     // the receiver's update window (UpdateReceiver.swift)
    @State private var updateFile: URL?

    @AppStorage("receiverPanel") private var kept = true     // open the next time too
    @State private var panel = PlayerView.opens
    static var opens: Bool { UserDefaults.standard.object(forKey: "receiverPanel") == nil || UserDefaults.standard.bool(forKey: "receiverPanel") }
    @State private var folded = !PlayerView.opens   // its icons are in the bar
    @State private var over = false   // the mouse, over the icons in the bar
    @Environment(\.accessibilityReduceMotion) private var still

    /// The sound (BAE's own), with the receiver and the Tone bar floating over it: ETA Player's window.
    var body: some View {
        sound
        .safeAreaInset(edge: .bottom) { toneBar.padding(.horizontal, 16).padding(.bottom, 16) }
        .frame(maxWidth: 720).frame(maxWidth: .infinity)
        .padding(.trailing, panel ? 378 : 0).animation(still ? nil : .easeOut(duration: 0.3), value: panel)   // unlike ETA Player's songs, the controls stay clear of the receiver
        .overlay(alignment: .top) {   // what scrolls up fades out behind the window's buttons
            LinearGradient(stops: [.init(color: .paper, location: 0.55), .init(color: .paper.opacity(0), location: 1)], startPoint: .top, endPoint: .bottom)
                .frame(height: 60).padding(.top, -52).allowsHitTesting(false).accessibilityHidden(true)
        }
        .overlay(alignment: .topTrailing) { if !folded { receiver } }
        .overlay(alignment: .topTrailing) {   // what the icons stand for, below the bar
            if over, !panel { EtaPanel(p: engine, tag: true).padding(.top, 6).padding(.trailing, 8).allowsHitTesting(false).transition(.opacity) }
        }
        .animation(.easeOut(duration: 0.15), value: over)
        .frame(minWidth: 900, minHeight: 640)
        .background { Color.paper.ignoresSafeArea() }
        .navigationTitle("")
        .toolbar { bar }
        .toolbarBackground(.hidden, for: .windowToolbar)
        .confirmationDialog("Unpair BAE from the receiver?", isPresented: $askUnpair) {
            Button("Unpair", role: .destructive) { engine.run("unpair") }
        } message: { Text("BAE looks for a receiver again straight away. To keep it off this one, set Sender to Standby first.") }
        .sheet(isPresented: $updating) { UpdateReceiver(p: engine, file: $updateFile) }
        .onDrop(of: [.fileURL], isTargeted: nil) { providers in   // an update file for the receiver
            _ = providers.first?.loadObject(ofClass: URL.self) { u, _ in
                if let u, u.pathExtension.lowercased() == "update" { Task { @MainActor in updateFile = u; updating = true } }
            }
            return true
        }
        .alert("BAE", isPresented: Binding(get: { engine.message != nil }, set: { if !$0 { engine.message = nil } })) {
            Button("OK") { engine.message = nil }
        } message: { Text(engine.message ?? "") }
    }

    /// The receiver: glass at the right, as tall as what it shows, growing out of its icons in the bar.
    private var receiver: some View {
        let shape = RoundedRectangle(cornerRadius: 20, style: .continuous)
        return Grow(open: panel, still: still, done: { folded = !panel }) {
            EtaPanel(p: engine, pairedRow: { AnyView(ExpertRow(engine: engine, name: $0, caption: $1, toggle: $2)) }, sidebar: true).scrollContentBackground(.hidden)
                .background(Color.paper.opacity(0.7)).background(.regularMaterial).clipShape(shape)
                .overlay { shape.strokeBorder(.white.opacity(0.18)).allowsHitTesting(false) }
                .shadow(color: .black.opacity(0.3), radius: 14, y: 4)
        }
        .frame(width: 350 + 40).padding(.top, -44).padding(.bottom, 16)   // 20 on each side for the shadow; up to the window's top
    }

    private func show(_ on: Bool) { kept = on; panel = on; if on { folded = false } }

    @ToolbarContentBuilder private var bar: some ToolbarContent {
        // The buttons to the right. macOS's own spacer: a Spacer in an item could get glass behind it, a thin empty pill.
        if #available(macOS 26, *) { ToolbarSpacer(.flexible, placement: .principal) } else { ToolbarItem(placement: .principal) { Spacer() } }
        ToolbarItem(placement: .primaryAction) {
            Menu {
                Button("Update Receiver from a File…") { updateFile = nil; updating = true }
                Button("Unpair from Receiver…") { askUnpair = true }.disabled(engine.status["paired"] as? Bool != true)
            } label: { Label("More", systemImage: "ellipsis") }.menuIndicator(.hidden)
        }
        if #available(macOS 26, *) {
            ToolbarSpacer(.fixed, placement: .primaryAction)
            ToolbarItem(placement: .primaryAction) { way }.sharedBackgroundVisibility(folded ? .automatic : .hidden)
        } else { ToolbarItem(placement: .primaryAction) { way } }
    }

    /// The way to the DAC: its icons are here or in the receiver, never in both.
    @ViewBuilder private var way: some View {
        if folded { EtaPanel(p: engine, pill: { show(true) }, over: $over).accessibilityHint("Shows the receiver") }
        else {
            Button { show(false) } label: { Image(systemName: "xmark").font(.system(size: 12, weight: .semibold)).frame(width: 28, height: 28).contentShape(Circle()) }
                .buttonStyle(.plain).modifier(Round()).help("Hide the receiver").accessibilityLabel("Hide Receiver").padding(.trailing, 20).frame(width: 364, alignment: .trailing)
        }
    }

    private var sound: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                if parts.state != .ok || parts.error != nil || engine.state == .paused(.noService) { installCard.padding(.bottom, 12) }
                if let c = engine.changed { changedCard(c.advice).padding(.bottom, 12) }
                if let a = engine.advice { adviceCard(a).padding(.bottom, 12) }
                path
                section("Presets", peek: m.name, open: $showPresets) { presets }
                section("Sound path", peek: m.order == Array(0..<7) ? "" : "Your own order", open: $showOrder) { soundPath }
                section("Customize", peek: "", open: $showCustomize) {
                    HStack { Text("Open at login"); Spacer(); Toggle("Open at login", isOn: Binding(get: { m.openAtLogin }, set: { m.setOpenAtLogin($0) })).labelsHidden().toggleStyle(.switch) }.padding(.top, 10)
                }
            }
            .padding(.horizontal, 16).padding(.vertical, 14)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.bmOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.harmOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.satOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.xfOn)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: m.conv.on)
            .animation(.timingCurve(0.22, 1, 0.36, 1, duration: 0.3), value: toneOpen)
            .modifier(GlassButtons())
            .foregroundStyle(Color.ink)
            .font(.system(size: 13))
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in parts.refresh() }
        .alert("What changed in your sound", isPresented: Binding(get: { m.news != nil }, set: { if !$0 { m.news = nil } })) {
            Button("OK") { m.news = nil }
        } message: { Text((m.news ?? "") + " Your old settings are kept on this Mac.") }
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
        case .outdated: ("Finish updating BAE",   // an older baed plays on, and refuses another version's settings
                         "Your Mac still plays through the older BAE. This version's fixes aren't working yet, and the controls below may do nothing. Update asks for your password; sound stops for a moment.")
        case .ok: ("BAE's background service isn't running",
                   "BAE can't play without it. Repair puts BAE's driver and service in place again and starts them; your settings and pairing stay. It asks for your password; sound stops for a moment.")
        default: ("Install BAE's driver and service",
                  "BAE Player adds the BAE output to Sound settings and starts BAE's background service. It asks for your password once; sound stops for a moment.")
        }
        return VStack(alignment: .leading, spacing: 8) {
            Text(title).font(.system(size: 14, weight: .semibold))
            Text(body).foregroundStyle(Color.soft).fixedSize(horizontal: false, vertical: true)
            if parts.state != .notInApplications && parts.state != .newerInstalled {
                HStack(spacing: 10) {
                    Button(parts.state == .outdated ? "Update" : parts.state == .ok ? "Repair" : "Install") { parts.install() }
                        .modifier(GlassButtons(prominent: true)).tint(.bae(0xbd3f2a, 0xc4452f)).disabled(parts.busy)
                    if parts.busy { ProgressView().controlSize(.small) }
                }.padding(.top, 2)
            }
            if let e = parts.error { Text(e).font(.system(size: 12)).foregroundStyle(Color.alarm) }
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .modifier(Sheet(lit: .asked))
    }

    /// The sound keeps dropping out, and what would help: one button does it.
    private func adviceCard(_ a: Advice) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(a.title).font(.system(size: 14, weight: .semibold))
            Text(a.text + " The music stops for a moment.").foregroundStyle(Color.soft).fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 10) {
                Button(a.button) { engine.takeAdvice() }.modifier(GlassButtons(prominent: true)).tint(a.trouble ? .bae(0xbd3f2a, 0xc4452f) : .tileBlue)
                Button("Not Now") { engine.refuseAdvice() }
            }.padding(.top, 2)
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .modifier(Sheet(lit: a.trouble ? .asked : .calm))
    }

    /// What BAE changed by itself, and the way back.
    private func changedCard(_ a: Advice) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(a.done).font(.system(size: 14, weight: .semibold))
            Text(a.text).foregroundStyle(Color.soft).fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 10) {
                Button("OK") { engine.keepChange() }.modifier(GlassButtons(prominent: true)).tint(.tileBlue)
                Button("Undo") { engine.undoChange() }.help("BAE then asks before it changes anything, until you quit BAE Player")
            }.padding(.top, 2)
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .modifier(Sheet(lit: .calm))
    }

    private var toneColor: Color {
        switch engine.state { case .paused: return .soft; default: return !m.toneOn ? .soft : m.anyEffect ? .glow : .tileBlue }
    }

    /// Tone, floating over the sound: always at hand, as the player is in ETA Player.
    private var toneBar: some View {
        HStack(spacing: 14) {
            Image(systemName: "waveform").font(.system(size: 22, weight: .semibold)).foregroundStyle(toneColor).accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 1) {
                Text("Tone").fontWeight(.semibold)
                Text(engine.baeChosen ? (m.toneOn ? m.name : "Off") : "Choose BAE as your output to hear it").font(.callout).foregroundStyle(.secondary)
            }.lineLimit(1)
            Spacer(minLength: 0)
            if !engine.baeChosen { Button("Use BAE") { engine.chooseBAE() }.modifier(GlassButtons()) }
            Toggle("Tone", isOn: Binding(get: { m.toneOn }, set: { on in
                if !on && !warnedLevel && m.bmOn && m.bmDb > 0 { askLevel = true } else { m.toneOn = on }
            })).labelsHidden().toggleStyle(.switch).tint(toneColor)
        }
        .padding(.leading, 24).padding(.trailing, 22).frame(height: 60).modifier(Floating())
        .environment(\.controlActiveState, .key)   // readable behind other windows too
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
                    Text("Tone").font(.headline)
                    Spacer()
                    Fold(open: toneOpen)
                }
                .padding(.leading, 40).padding(.trailing, 12).padding(.top, 12)
                .contentShape(Rectangle()).onTapGesture { toneOpen.toggle() }
                if toneOpen {
                    bmodeCard
                    harmonicsCard
                    saturatorCard
                    crossfeedCard
                    convolutionCard
                } else {
                    foldedTone
                }
                Text(engineNote).foregroundStyle(parts.state == .outdated ? Color.asked : Color.soft).padding(.leading, 40).padding(.top, 8)
                PathCard(lit: sourceLit) {
                    VStack(alignment: .leading, spacing: 0) {
                        HStack {
                            Text("Output").font(.headline)
                            Spacer()
                            Text(receiverText).fontWeight(.semibold)
                        }
                        if looking { Text(pairingNote).font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4) }
                        Knob(label: "Gain", value: $m.gain, range: -20...20, step: 0.5, format: { $0 == 0 ? "0 dB" : "\($0 > 0 ? "+" : "")\($0.formatted()) dB" },
                             tint: m.gain > 0 ? .asked : .calm, onChange: m.changed)
                        if m.gain > 0 && m.guardMode == 0 {
                            Text("Above 0 dB with the peak guard off, it will clip.").font(.system(size: 12)).foregroundStyle(Color.asked).padding(.top, 4)
                        }
                        Choose(label: "Peak guard", groups: [("", [(1, "Intelligent (peak limiter)"), (2, "Gain limit"), (0, "Off")])],
                               selection: Binding(get: { m.guardMode }, set: { m.guardMode = $0; m.changed() })).padding(.top, 10)
                        Text(["Off: B-Mode, Harmonics and the Saturator can clip.", "Holds peaks at −0.3 dBFS as they come, like a mastering limiter.",
                              "Processes nothing: Gain never goes above 0 dB, and B-Mode makes 2 dB more room. Harmonics and the Saturator can still clip."][m.guardMode])
                            .foregroundStyle(Color.soft).padding(.top, 6)
                        Choose(label: "Output rate", groups: [("", outputRates)], selection: $engine.outTarget).padding(.top, 10)
                        Choose(label: "Processing rate", groups: [("", [(1, "Same as output"), (2, "2× source"), (4, "4× source"), (8, "8× source"), (16, "16× source")])], selection: $engine.processing).padding(.top, 10)
                        Text("Aliasing is kept down automatically at any rate.").font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        if (engine.outTarget != 0 || engine.processing > 1) && engine.rate > 0 {
                            Text(outRateNote).font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }
                        if let line = formatLine {
                            HStack(spacing: 10) {
                                Text("format").foregroundStyle(Color.soft)
                                Text(line).font(.system(size: 12, design: .monospaced))
                            }.font(.system(size: 12)).padding(.top, 6)
                        }
                        Group {
                            Choose(label: "Upsampling filter", groups: [("", [(0, "Linear phase"), (1, "Long linear phase"), (2, "Minimum phase"), (4, "Sinc")])], selection: $engine.filter).padding(.top, 10)
                            Text([0: "Even ringing before and after sharp sounds; flat to 20 kHz.",
                                  1: "Steeper and longer: keeps more of the top octave, cleaner above it.",
                                  2: "No ringing before sharp sounds; all of it after, as in analogue filters.",
                                  4: "Near brick-wall: flat to 21.6 kHz (at 44.1 kHz), its images 150 dB down; the longest ringing."][engine.filter] ?? "")
                                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }.unused(engine.outTarget == 0 && engine.processing <= 1, "Used when the output or processing rate is above your music's.")
                        Group {
                            Choose(label: "DSD modulator", groups: [("", [(0, "Standard (5th order)"), (1, "Precision (7th order)")])], selection: $engine.modulator).padding(.top, 10)
                            Text(engine.modulator == 0 ? "Noise pushed above the audio band from 0 Hz up."
                                                       : "Lower noise near 20 kHz: about 18 dB at DSD64; little difference from DSD256 up.")
                                .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        }.unused(!(64...1024).contains(engine.outTarget), "Used when the output rate is DSD.")
                    }
                }
            }
        }
    }

    private var outputRates: [(Int, String)] {
        let own = engine.outTarget > 1000 && !engine.dsdHow.indices.contains { 64 << $0 == engine.outTarget } ? [engine.outTarget] : []
        return [(0, "Same as source"), (1, engine.dacRates.last.map { "Highest the DAC takes (\(khz(Float64($0))))" } ?? "Highest the DAC takes")]
            + Set(engine.dacRates + own).sorted().map { ($0, khz(Float64($0))) }
            + engine.dsdHow.enumerated().map { i, how in (64 << i, "DSD\(64 << i)" + (how == 1 ? "" : how == 2 ? " (DoP)" : " (not with this DAC and DSD setting)")) }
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

    private var looking: Bool { ["DISCOVERING", "FAULT", "", "RESTARTING"].contains(engine.sender["state"] as? String ?? "") }

    private var pairingNote: String {
        "BAE is its own ETA sender\(engine.activeIface.isEmpty ? "" : " on \(engine.activeIface)"). If the receiver already has a sender, pair BAE from the receiver: press p in eta-tui there."
    }

    private var engineNote: String {
        if parts.state == .outdated { return "Still the older BAE: press Update above." }
        switch engine.state {
        case .playing: return "Playing through BAE" + (engine.guardDB > 0.05 ? " · peak guard holding back \(String(format: "%.1f", engine.guardDB)) dB" : "")
        case .idle: return "Waiting for apps to play to BAE"
        case .paused(.noService): return parts.state == .ok ? "BAE's background service isn't running: see above." : "BAE's background service isn't installed yet: see above."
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
            m.satOn ? ("Saturator", satText) : nil,
            m.xfOn ? ("Crossfeed", m.xfMode) : nil,
            m.conv.on ? ("Convolution", engine.irName) : nil,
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
            Fold(open: open.wrappedValue)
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
                        .frame(width: 48).multilineTextAlignment(.trailing).modifier(Field())
                    Text("Hz").foregroundStyle(Color.soft)
                }
                Spacer()
                HStack(spacing: 6) {
                    Text("Q")
                    Button("‹") { m.nQ = NotchGraph.stepQ(m.nQ, -1); m.changed() }.controlSize(.small).accessibilityLabel("Lower Q")
                    TextField("", value: Binding(get: { m.nQ }, set: { m.nQ = min(max(($0 * 10).rounded() / 10, 0.1), 20); m.changed() }),
                              format: .number.precision(.fractionLength(1)))
                        .frame(width: 30).multilineTextAlignment(.center).modifier(Field())
                    Button("›") { m.nQ = NotchGraph.stepQ(m.nQ, 1); m.changed() }.controlSize(.small).accessibilityLabel("Higher Q")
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
        (tubes + others).first { $0.0 == m.model }?.1 ?? ""
    }

    private var harmonicsCard: some View {
        PathCard(lit: m.harmOn ? .glow : nil, offWire: !m.harmOn, tapBubble: { m.harmOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Harmonics", modelName + (m.drive > 0 ? " · drive +\(m.drive.formatted()) dB" : ""), m.harmOn, open: $harmOpen)
                if harmOpen { VStack(alignment: .leading, spacing: 0) {
                    Choose(label: "Model", groups: [("Tubes", tubes), ("Other", others)], selection: Binding(get: { m.model }, set: { m.pickModel($0) })).padding(.top, 10)
                    Knob(label: "Drive", value: $m.drive, range: 0...12, step: 0.5, format: { "\($0.formatted()) dB" }, unit: "dB", onChange: m.changed)
                    Knob(label: "Mix", value: $m.mix, range: 0...100, step: 1, format: { "\(Int($0))%" }, onChange: m.changed)
                    HarmonicBars(values: m.harmonics)
                    let total = sqrt(m.harmonics.reduce(0) { $0 + Double($1 * $1) })
                    let top = m.harmonics.firstIndex(of: m.harmonics.max() ?? 0) ?? 0
                    Text("Total harmonic \(String(format: "%.1f", total))%, mostly the \(["2nd", "3rd", "4th", "5th", "6th"][top]).")
                        .foregroundStyle(Color.calm).padding(.top, 6)
                }.opacity(m.harmOn ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top))) }
            }
        }
    }

    private var satText: String { ["stereo", "mid only", "side only"][m.through] }

    /// The Saturator (popup.html #menu-sat): what goes through, where the bands meet, and each band's shape, drive and mix.
    private var saturatorCard: some View {
        PathCard(lit: m.satOn ? .glow : nil, offWire: !m.satOn, tapBubble: { m.satOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Saturator", satText, m.satOn, open: $satOpen)
                if satOpen { VStack(alignment: .leading, spacing: 0) {
                    Pills(items: [("0", "Stereo"), ("1", "Mid"), ("2", "Side")], selection: Binding(get: { "\(m.through)" }, set: { m.through = Int($0) ?? 0 }), onChange: { m.changed() })
                    Text(["Left and right both go through the bands.", "Only the mid (vocals, kick, bass) goes through; the side stays clean.",
                          "Only the side (width, reverb) goes through; the mid stays clean."][m.through])
                        .font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                    CrossoverGraph(m: m)
                    HStack(alignment: .top, spacing: 8) { ForEach(0..<3, id: \.self) { bandControls($0) } }.padding(.top, 8)
                }.opacity(m.satOn ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top))) }
            }
        }
    }

    private func bandControls(_ b: Int) -> some View {
        let off = m.bands[b].shape == "off", h = m.bandHarmonics[b], total = sqrt(h.reduce(0) { $0 + Double($1 * $1) })
        return VStack(alignment: .leading, spacing: 4) {
            Text(["Bass", "Mid", "Treble"][b]).fontWeight(.semibold)
            Text(["below \(hzText(m.xo[0]))", "\(hzText(m.xo[0])) to \(hzText(m.xo[1]))", "above \(hzText(m.xo[1]))"][b]).font(.system(size: 10.5)).foregroundStyle(Color.soft).lineLimit(1)
            Choose(label: "Shape", groups: [("", [("off", "Off")]), ("Saturators", sats), ("Tubes", tubes), ("Other", others)],
                   selection: Binding(get: { m.bands[b].shape }, set: { m.bands[b].shape = $0; m.changed() }), bare: true)
            HStack(alignment: .bottom, spacing: 3) {   // 2nd to 6th, 0.001% to 100%
                ForEach(0..<5, id: \.self) { i in
                    RoundedRectangle(cornerRadius: 4, style: .continuous).fill(Color.bae(satColours[b][i], satColours[b][i]).gradient.opacity(off ? 0.3 : 1))
                        .frame(height: max(1, 36 * min(1, (log10(max(Double(h.count > i ? h[i] : 0), 0.001)) + 3) / 5)))
                }
            }.frame(height: 36, alignment: .bottom).accessibilityHidden(true)
            Text(off ? "Clean." : "Total \(String(format: total < 1 ? "%.2f" : "%.1f", total))%").font(.system(size: 10.5)).foregroundStyle(Color.soft)
            Group {
                Knob(label: "Drive", value: $m.bands[b].drive, range: 0...12, step: 0.5, format: { "\($0)" }, unit: "dB", onChange: m.changed)
                Knob(label: "Mix", value: $m.bands[b].mix, range: 0...100, step: 1, format: { "\($0)" }, unit: "%", onChange: m.changed)
            }.disabled(off).opacity(off ? 0.45 : 1).controlSize(.small)
        }
        .padding(10).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.well, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
    }

    private var crossfeedCard: some View {
        PathCard(lit: m.xfOn ? .glow : nil, offWire: !m.xfOn, tapBubble: { m.xfOn.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Crossfeed", m.xfMode, m.xfOn, open: $xfOpen)
                if xfOpen { VStack(alignment: .leading, spacing: 0) {
                    Pills(items: feeds.map { ($0, $0.prefix(1).uppercased() + $0.dropFirst()) },
                          selection: Binding(get: { m.xfMode }, set: { m.pickFeed($0) }), onChange: {})
                    if m.xfMode == "resistor" { ResistorDrawing(res: m.fres, src: m.fsrc, on: true) }
                    else { Stage(mode: m.xfMode, db: m.fdb, us: m.fus, hz: m.fhz, on: true) }
                    if m.xfMode != "mono" && m.xfMode != "resistor" {
                        Knob(label: "Amount", value: $m.fdb, range: 1...15, step: 0.5, format: { "\u{2212}\($0.formatted()) dB" }, onChange: m.feedMoved)
                        Knob(label: "Cutoff", value: $m.fhz, range: 300...2000, step: 10, format: { "\(Int($0)) Hz" }, onChange: m.feedMoved)
                        Knob(label: "Delay", value: $m.fus, range: 100...700, step: 10, format: { "\(Int($0)) µs" }, tint: m.fus > 630 ? .asked : .calm, onChange: m.feedMoved)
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

    /// Convolution with a file of one's own (popup.html #convKnobs, ir.html).
    private var convolutionCard: some View {
        PathCard(lit: m.conv.on ? .glow : nil, offWire: !m.conv.on, tapBubble: { m.conv.on.toggle(); m.changed() }) {
            VStack(alignment: .leading, spacing: 0) {
                effectHeader("Convolution", engine.irName, m.conv.on, open: $convOpen)
                if convOpen { VStack(alignment: .leading, spacing: 0) {
                    HStack {
                        Button(engine.irName.isEmpty ? "Load an impulse response (.wav)…" : "Replace…") {
                            let p = NSOpenPanel()
                            p.allowedContentTypes = [.wav]
                            p.message = "A mono or stereo WAV of up to 10 seconds: a room, or a correction for headphones or speakers."
                            if p.runModal() == .OK { engine.setIr(p.url) }
                        }
                        if !engine.irName.isEmpty { Button("Remove") { engine.setIr(nil); m.conv.on = false; m.changed() } }
                    }.disabled(engine.state == .paused(.noService)).padding(.top, 10)
                    if !engine.irError.isEmpty { Text(engine.irError).foregroundStyle(Color.alarm).padding(.top, 6) }
                    if engine.irName.isEmpty {
                        Text(m.conv.on ? "Load an impulse response to use Convolution." : "Adds the sound of a room, or corrects headphones or speakers, from a file of yours.").font(.system(size: 12)).foregroundStyle(m.conv.on ? Color.asked : Color.soft).padding(.top, 6)
                    } else {
                        Text(engine.irInfo).font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 6)
                        Knob(label: "Mix", value: $m.conv.mix, range: 0...100, step: 1, format: { "\(Int($0))%" }, onChange: m.changed)
                        Knob(label: "Output trim", value: $m.conv.trim, range: -24...12, step: 0.5, format: { "\($0.formatted()) dB" }, onChange: m.changed)
                        Knob(label: "Wet delay", value: $m.conv.delay, range: 0...50, step: 1, format: { "\(Int($0)) ms" }, onChange: m.changed)
                        Knob(label: "Length", value: $m.conv.length, range: 10...100, step: 1, format: { "\(Int($0))%" }, onChange: m.changed)
                        Choose(label: "Channels", groups: [("", [(0, "As in the file"), (1, "Left channel to both"), (2, "Right channel to both"), (3, "Swap left and right")])],
                               selection: Binding(get: { m.conv.channels }, set: { m.conv.channels = $0; m.changed() })).padding(.top, 10)
                        HStack { Text("Normalize"); Spacer(); Toggle("Normalize", isOn: Binding(get: { m.conv.norm }, set: { m.conv.norm = $0; m.changed() })).labelsHidden().toggleStyle(.switch) }.padding(.top, 10)
                        Text(m.conv.norm ? "A level that suits reverbs, as in BAE for Chrome. A correction file comes out very quiet: turn this off for one."
                             : "As loud as the file makes it, 12 dB louder than the music at most.").font(.system(size: 12)).foregroundStyle(Color.soft).padding(.top, 4)
                        Text(m.conv.on ? "Convolution is on. It delays the sound by up to 16 ms." : "Convolution is off.").foregroundStyle(m.conv.on ? Color.calm : Color.soft).padding(.top, 8)
                    }
                }.opacity(m.conv.on || engine.irName.isEmpty ? 1 : 0.5).transition(.opacity.combined(with: .move(edge: .top))) }
            }
        }
    }

    // MARK: Sections below the path

    private func section<C: View>(_ title: String, peek: String, open: Binding<Bool>, @ViewBuilder content: () -> C) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                Text(title).font(.headline)
                Spacer()
                if !open.wrappedValue { Text(peek).fontWeight(.semibold) }
                Fold(open: open.wrappedValue)
            }.contentShape(Rectangle()).onTapGesture { open.wrappedValue.toggle() }
            if open.wrappedValue { content() }
        }
        .padding(.horizontal, 12).padding(.vertical, 10)
        .modifier(Sheet())
        .padding(.top, 12)
    }

    /// The stages' order (popup.js showOrder).
    private var soundPath: some View {
        let path = m.order, after = path[((path.firstIndex(of: 6) ?? 0) + 1)...].map { stageNames[$0] }
        return VStack(alignment: .leading, spacing: 4) {
            ForEach(Array(path.enumerated()), id: \.element) { i, stage in
                HStack {
                    Text("\(i + 1). \(stageNames[stage])")
                    Spacer()
                    Button("↑") { m.move(stage, by: -1) }.disabled(i == 0).accessibilityLabel("Move \(stageNames[stage]) up")
                    Button("↓") { m.move(stage, by: 1) }.disabled(i == path.count - 1).accessibilityLabel("Move \(stageNames[stage]) down")
                }.controlSize(.small)
            }
            if !after.isEmpty {
                Text("Peak guard isn't last: \(after.joined(separator: ", ")) can push the sound past its limit. BAE still holds it at full scale.")
                    .font(.system(size: 12)).foregroundStyle(Color.asked)
            }
            if path != [0, 1, 2, 3, 5, 6] { Button("Usual order") { m.order = Array(0..<7); m.changed() }.controlSize(.small) }
        }.padding(.top, 8)
    }

    private var presets: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack {
                TextField("Name this sound", text: $presetName).modifier(Field())
                Button("Save") { m.savePreset(presetName) }
            }.padding(.top, 8)
            HStack {
                TextField("Paste a BAE preset link", text: $pasted).modifier(Field())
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
                .controlSize(.small)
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
    @StateObject private var update = PlayerUpdate()   // CheckUpdate.swift

    var body: some Scene {
        Window("BAE Player", id: "main") {
            PlayerView(m: m, engine: m.engine, parts: parts)
        }
        .defaultSize(width: 960, height: 860)
        .windowResizability(.contentMinSize)
        .windowToolbarStyle(.unified(showsTitle: false))
        .commands {
            CommandGroup(after: .appInfo) {
                Button("Check for Updates…") { update.check() }.disabled(update.busy || parts.busy)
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
