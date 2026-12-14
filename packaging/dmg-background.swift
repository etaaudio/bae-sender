// The DMG window's background, in BAE Player's palette. SPDX-License-Identifier: MPL-2.0
// swiftc -O packaging/dmg-background.swift -o build/dmg-background
// build/dmg-background <out.png> <scale 1|2> <version>
// 640 x 400 points: the name at the top, BAE Player and Applications on a card with an arrow from one
// to the other, the steps below, all within the top 370 points (Finder's tab bar, when shown, covers
// the rest). packaging/macos-dmg.sh places the icons at x 170 and 470, y 177.
import AppKit

let args = CommandLine.arguments
guard args.count == 4, let scale = Double(args[2]) else {
    FileHandle.standardError.write("usage: dmg-background <out.png> <1|2> <version>\n".data(using: .utf8)!)
    exit(2)
}
let (w, h) = (640.0, 400.0)
func rgb(_ v: Int) -> NSColor {
    NSColor(srgbRed: CGFloat((v >> 16) & 255) / 255, green: CGFloat((v >> 8) & 255) / 255, blue: CGFloat(v & 255) / 255, alpha: 1)
}
let paper = rgb(0xf4f5f7), ink = rgb(0x16181d), soft = rgb(0x596070), groove = rgb(0xd7dbe2), glow = rgb(0xe8a33d), card = rgb(0xffffff)

let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(w * scale), pixelsHigh: Int(h * scale), bitsPerSample: 8,
                           samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
rep.size = NSSize(width: w, height: h)
NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
let flip = NSAffineTransform()   // top-left origin, as Finder positions icons
flip.translateX(by: 0, yBy: CGFloat(h)); flip.scaleX(by: 1, yBy: -1); flip.concat()

paper.setFill(); NSRect(x: 0, y: 0, width: w, height: h).fill()

func text(_ s: String, _ x: Double, _ y: Double, _ size: CGFloat, _ color: NSColor, weight: NSFont.Weight = .regular, center: Bool = false) {
    let p = NSMutableParagraphStyle(); p.alignment = center ? .center : .left
    let a: [NSAttributedString.Key: Any] = [.font: NSFont.systemFont(ofSize: size, weight: weight), .foregroundColor: color, .paragraphStyle: p]
    let str = NSAttributedString(string: s, attributes: a)
    let r = center ? NSRect(x: x - 300, y: y, width: 600, height: Double(size) * 1.6) : NSRect(x: x, y: y, width: 560, height: Double(size) * 1.6)
    NSGraphicsContext.saveGraphicsState()   // text upright in the flipped context
    let t = NSAffineTransform(); t.translateX(by: 0, yBy: CGFloat(r.minY * 2 + r.height)); t.scaleX(by: 1, yBy: -1); t.concat()
    str.draw(in: r)
    NSGraphicsContext.restoreGraphicsState()
}

// The name: a glowing dot, as on BAE Player's Tone tile
glow.setFill(); NSBezierPath(ovalIn: NSRect(x: 40, y: 38, width: 14, height: 14)).fill()
text("eta-bae", 64, 30, 24, ink, weight: .semibold)
text(args[3], 160, 38, 14, soft)
text("BAE's sound for ETA", 64, 62, 13, soft)

// The card the two icons sit on, and the arrow: drag BAE Player onto Applications
let cardRect = NSRect(x: 40, y: 92, width: 560, height: 170)
let cardPath = NSBezierPath(roundedRect: cardRect, xRadius: 14, yRadius: 14)
card.setFill(); cardPath.fill()
groove.setStroke(); cardPath.lineWidth = 1; cardPath.stroke()
glow.setStroke()
let arrow = NSBezierPath(); arrow.lineWidth = 3; arrow.lineCapStyle = .round; arrow.lineJoinStyle = .round
arrow.move(to: NSPoint(x: 255, y: 167)); arrow.line(to: NSPoint(x: 385, y: 167))
arrow.move(to: NSPoint(x: 371, y: 155)); arrow.line(to: NSPoint(x: 385, y: 167)); arrow.line(to: NSPoint(x: 371, y: 179))
arrow.stroke()

// The steps
text("1  Drag BAE Player to Applications", 40, 278, 14, ink, weight: .medium)
text("2  Open it there and choose Install, then pick BAE in Sound settings", 40, 300, 14, ink, weight: .medium)
text("Not notarized yet: if macOS won't open it, use Open Anyway in System Settings › Privacy & Security.", 40, 330, 11, soft)

NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: args[1]))
