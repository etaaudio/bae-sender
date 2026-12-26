// The glass pieces of ETA Player's window (ETA's mac/App/ETAPlayer.swift, MIT), for BAE Player's: kept alike by hand.
// ponytail: copies; they belong in eta-sender beside EtaPanel.swift once a third app wants them.
// SPDX-License-Identifier: MIT
import SwiftUI

/// The player's glass: clear, with light on its edge. Solid where there is no glass.
struct Floating: ViewModifier {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accessibilityReduceTransparency) private var plain

    func body(content: Content) -> some View {
        let dark = scheme == .dark
        Group {
            if #available(macOS 26, *), !plain {
                content.background(.white.opacity(dark ? 0.04 : 0.18), in: Capsule()).glassEffect(.regular.interactive(), in: .capsule)
            } else {
                content.background(dark ? Color(white: 0.2) : .white, in: Capsule())
            }
        }
        .overlay { Capsule().strokeBorder(LinearGradient(colors: [.white.opacity(dark ? 0.3 : 0.9), .white.opacity(dark ? 0.08 : 0.4)], startPoint: .top, endPoint: .bottom), lineWidth: 1).allowsHitTesting(false) }
        .shadow(color: .black.opacity(dark ? 0.4 : 0.2), radius: 16, y: 6)
    }
}

/// Glass like that of the bar's other buttons.
struct Round: ViewModifier {
    func body(content: Content) -> some View { if #available(macOS 26, *) { content.glassEffect(.regular.interactive(), in: .circle) } else { content } }
}

/// The receiver growing out of its three icons in the bar, and back. Its layer is moved, scaled and cut by macOS: nothing is laid out or drawn again on the way.
struct Grow<Content: View>: NSViewRepresentable {
    let open: Bool, still: Bool, done: () -> Void
    @ViewBuilder let content: Content

    func makeNSView(context: Context) -> Host { let v = Host(rootView: AnyView(EmptyView())); v.safeAreaRegions = []; v.sizingOptions = []; v.wantsLayer = true; return v }
    func updateNSView(_ v: Host, context: Context) {
        v.rootView = AnyView(VStack(spacing: 0) {
            content.padding(.horizontal, 20).onGeometryChange(for: CGFloat.self) { $0.size.height } action: { [weak v] in v?.tall = $0 }
            Spacer(minLength: 0)
        })
        v.done = done
        v.show(open, still: still)
    }

    final class Host: NSHostingView<AnyView> {
        var tall: CGFloat = 0, done: () -> Void = {}
        private var open: Bool?, growing = false

        /// Below the receiver the songs get the mouse.
        override func hitTest(_ p: NSPoint) -> NSView? {
            let q = convert(p, from: superview), y = isFlipped ? q.y : bounds.height - q.y
            return open == true && y <= tall && q.x >= 20 && q.x <= bounds.width - 20 ? super.hitTest(p) : nil
        }

        func show(_ on: Bool, still: Bool) {
            if on == open { return }
            let start = open == nil && window == nil && NSApp.windows.allSatisfy { !$0.isVisible }   // open when the program starts: just there
            open = on
            if still || start { if !on { DispatchQueue.main.async { self.done() } }; return }
            if on { growing = true; alphaValue = 0; needsLayout = true } else { run(false) }
        }
        override func layout() {
            super.layout()
            if growing, bounds.height > 0, window != nil { growing = false; DispatchQueue.main.async { self.alphaValue = 1; self.run(true) } }
        }

        private func run(_ on: Bool) {
            guard let layer else { return done() }
            let up = !layer.contentsAreFlipped(), H = bounds.height, h = max(tall, 100)
            func rect(_ r: CGRect) -> CGRect { up ? CGRect(x: r.minX, y: H - r.maxY, width: r.width, height: r.height) : r }
            let s: CGFloat = 0.48, from = CGPoint(x: 195, y: H - 43), to = CGPoint(x: 314, y: H - 18)   // the middle icon, here and in the bar, from the bottom up
            var small = CATransform3DMakeTranslation(to.x - s * from.x, to.y - s * from.y, 0); small = CATransform3DScale(small, s, s, 1)
            let mask = CAShapeLayer()
            let row = CGPath(roundedRect: rect(CGRect(x: 20, y: 14, width: 350, height: 58)), cornerWidth: 29, cornerHeight: 29, transform: nil)
            let all = CGPath(roundedRect: rect(CGRect(x: 0, y: -20, width: 390, height: h + 40)), cornerWidth: 20, cornerHeight: 20, transform: nil)
            CATransaction.begin()
            CATransaction.setAnimationDuration(0.3); CATransaction.setAnimationTimingFunction(CAMediaTimingFunction(controlPoints: 0.3, 0.7, 0.2, 1))
            CATransaction.setCompletionBlock { [weak self] in
                guard let self else { return }
                if self.open == on { layer.mask = nil; if !on { self.done() } }   // else it already goes the other way
            }
            func go(_ l: CALayer, _ key: String, _ a: Any, _ b: Any) {
                let m = CABasicAnimation(keyPath: key); (m.fromValue, m.toValue) = on ? (a, b) : (b, a); m.fillMode = .both; m.isRemovedOnCompletion = on; l.add(m, forKey: "grow." + key)
            }
            mask.path = on ? all : row; layer.mask = mask
            go(mask, "path", row, all); go(layer, "transform", NSValue(caTransform3D: small), NSValue(caTransform3D: CATransform3DIdentity))
            CATransaction.commit()
        }
    }
}
