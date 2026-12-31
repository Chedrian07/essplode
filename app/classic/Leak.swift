// SPDX-License-Identifier: GPL-3.0-only
import AppKit
import SwiftUI

/// The main window's look: flat cream liquid on a flat ground, nothing translucent.
enum LeakColor {
    static func hex(_ v: UInt32) -> NSColor {
        NSColor(srgbRed: CGFloat(v >> 16 & 255) / 255, green: CGFloat(v >> 8 & 255) / 255, blue: CGFloat(v & 255) / 255, alpha: 1)
    }
    private static func pair(dark: UInt32, light: UInt32) -> Color {
        Color(nsColor: NSColor(name: nil) { $0.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? hex(dark) : hex(light) })
    }
    static let ground = pair(dark: 0x141216, light: 0xC7B5F3)
    static let text = pair(dark: 0xF7F3EA, light: 0x141216)   // on the ground
    static let dim = pair(dark: 0xC9C3B8, light: 0x2C2438)
    static let button = pair(dark: 0xF7F3EA, light: 0x141216)
    static let buttonText = pair(dark: 0x141216, light: 0xFFFFFF)
    static let liquid = Color(nsColor: hex(0xF7F3EA))
    static let ink = Color(nsColor: hex(0x141216))            // on the liquid
    static let selected = Color(nsColor: hex(0xB79CFF))
    static let screen = Color(nsColor: hex(0x2B2733))         // a machine without a picture
}

/// View > Dark Mode: how the window looks while the Mac is in dark mode. Light mode always looks the same.
enum DarkLook: String, CaseIterable, EnvironmentKey {
    case liquid, black, clean
    static let key = "darkLook"
    static let defaultValue = DarkLook.liquid
    var title: String {
        switch self {
        case .liquid: return "Cream Sidebar"
        case .black: return "Black with Liquid"
        case .clean: return "All Black"
        }
    }
}
extension EnvironmentValues {
    /// The look in use: `.liquid` in light mode, whatever is chosen for dark mode.
    var darkLook: DarkLook { get { self[DarkLook.self] } set { self[DarkLook.self] = newValue } }
}

/// When the liquid moves. Whatever the choice, it stands still while the window is hidden, and with the Mac's Reduce Motion on.
enum LiquidMotion: String, CaseIterable {
    case event, always, off
    static let key = "liquidMotion"
    var title: String {
        switch self {
        case .event: return "When Something Happens"
        case .always: return "Always"
        case .off: return "Off"
        }
    }
    static var current: LiquidMotion {
        if NSWorkspace.shared.accessibilityDisplayShouldReduceMotion { return .off }
        return UserDefaults.standard.string(forKey: key).flatMap(LiquidMotion.init) ?? .event
    }
}

/// Where things are in the main window, in its own coordinates (top left is 0, 0).
struct LeakGeometry: Equatable {
    static let sidebar: CGFloat = 210, listTop: CGFloat = 118, rowHeight: CGFloat = 46, rowStep: CGFloat = 54, listBottom: CGFloat = 64
    static let top: CGFloat = 62 // of the liquid along the top while there are no machines
    var size: CGSize = .zero
    var screen: CGRect = .zero
    var panel: CGRect = .zero // the liquid of Settings, Snapshots and Guest Tools, with the buttons under it
    var tallPanel: CGRect = .zero // of New machine, with the buttons in it

    init() {}
    init(size: CGSize, ratio: CGFloat) {
        self.size = size
        let left = Self.sidebar + min(90, max(52, size.width * 0.082)), right = size.width - min(40, max(26, size.width * 0.036))
        let top: CGFloat = 58, bottom = size.height - 118
        let w = max(1, min(right - left, (bottom - top) * ratio)), h = w / ratio
        screen = CGRect(x: left + (right - left - w) / 2, y: top + max(0, bottom - top - h) / 2, width: w, height: h).integral
        panel = CGRect(x: left - 12, y: top - 12, width: right - left + 24, height: max(1, bottom - top + 24)).integral
        tallPanel = CGRect(x: panel.minX, y: panel.minY, width: panel.width, height: max(1, size.height - 14 - panel.minY)).integral
    }
}

/// What the liquid has to show.
struct LeakState: Equatable {
    struct Row: Equatable { let id: String; let running: Bool }
    var geometry = LeakGeometry()
    var rows: [Row] = []
    var selected: String?
    enum Panel { case machine, new } // whose panel is open: the selected machine's, or New machine's
    var panel: Panel?
    var level: Double? // the selected machine's system is being installed: how far
    /// No machines: no sidebar either, the liquid hangs from the top of the window.
    var empty: Bool { rows.isEmpty && panel == nil }
    /// Where the rope comes from. Nil is the New machine button.
    var source: String? { panel == .new ? nil : selected }
}

/// A value that flows towards its target: it gets going slowly, moves at a steady pace and stops when it arrives.
struct Flow {
    var x: CGFloat = 0, v: CGFloat = 0
    mutating func step(to t: CGFloat, speed: CGFloat, dt: CGFloat, inertia: CGFloat = 5) -> Bool {
        guard x != t else { v = 0; return false }
        // Slower over the last stretch, like something thick levelling out.
        let want = (t > x ? speed : -speed) * min(1, 0.06 + abs(t - x) * 4)
        v += (want - v) * min(1, dt * inertia)
        let next = x + v * dt
        if (t - x) * (t - next) <= 0 || abs(t - next) < 0.0008 { x = t; v = 0; return false }
        x = next
        return true
    }
}

/// A springy value: the recoil of a string that snapped.
struct Spring {
    var x: CGFloat = 0, v: CGFloat = 0
    mutating func step(to t: CGFloat, stiffness: CGFloat, damping: CGFloat, dt: CGFloat, rest: CGFloat) -> Bool {
        v += ((t - x) * stiffness - v * damping) * dt
        x += v * dt
        if abs(v) < rest * 4 && abs(t - x) < rest { x = t; v = 0; return false }
        return true
    }
}

/// One rope of liquid between the sidebar and the frame round the screen.
struct Rope {
    enum Phase { case oozing, held, thinning, snapped }
    static let radius: CGFloat = 19
    var a: CGPoint, b: CGPoint
    var phase: Phase = .oozing
    var reach = Flow()        // oozing: how far it has got
    var thin: CGFloat = 0     // thinning: 0 whole, 1 about to snap
    var left = Spring(), right = Spring() // snapped: what is left at each end
    var sag = Spring()
    let snapAt: CGFloat = 0.58

    init(a: CGPoint, b: CGPoint) { self.a = a; self.b = b }

    mutating func letGo() {
        switch phase {
        case .oozing: phase = .snapped; left.x = reach.x; right.x = 0
        case .held: phase = .thinning
        default: break
        }
    }

    /// False once nothing of it moves any more.
    /// `snapped` is set in the step in which it breaks.
    mutating func step(_ dt: CGFloat, snapped: inout Bool) -> Bool {
        let hang: CGFloat
        switch phase {
        case .oozing: hang = 10
        case .held: hang = 3
        case .thinning: hang = 8 + 34 * thin
        case .snapped: hang = 16
        }
        let swinging = sag.step(to: hang, stiffness: 60, damping: 7, dt: dt, rest: 0.05)
        switch phase {
        case .oozing:
            if !reach.step(to: 1, speed: 1.9, dt: dt, inertia: 4) { phase = .held; sag.v += 60 } // it lands with a wobble
            return true
        case .held:
            return swinging
        case .thinning:
            // A thick string gives way slowly, then all at once.
            thin += dt * (0.55 + 2.2 * thin * thin)
            if thin >= 1 { thin = 1; phase = .snapped; left.x = snapAt; right.x = 1 - snapAt; snapped = true }
            return true
        case .snapped:
            let l = left.step(to: 0, stiffness: 70, damping: 11, dt: dt, rest: 0.004)
            let r = right.step(to: 0, stiffness: 70, damping: 11, dt: dt, rest: 0.004)
            return l || r
        }
    }
    var gone: Bool { phase == .snapped && left.x == 0 && right.x == 0 && left.v == 0 && right.v == 0 }

    func point(_ t: CGFloat) -> CGPoint {
        let s = t * t * (3 - 2 * t) // leaves and arrives level
        return CGPoint(x: a.x + (b.x - a.x) * t, y: a.y + (b.y - a.y) * s + sag.x * 4 * t * (1 - t))
    }

    private func thickness(_ t: CGFloat) -> CGFloat {
        let r = Rope.radius
        switch phase {
        case .oozing: // a thin body behind a heavy head
            let behind = max(0, reach.x - t)
            return r * (0.62 + 0.38 * min(1, behind * 1.2)) * (t > reach.x - 0.001 ? 0.9 : 1)
        case .held: return r
        case .thinning:
            let d = (t - snapAt) / 0.34, waist = exp(-d * d)
            let beads = 0.10 * thin * (1 + sin(t * 31)) * waist // the beads that form on a string before it breaks
            return max(0.7, r * (1 - thin * (0.45 + 0.55 * waist) + beads))
        case .snapped: return r * 0.42
        }
    }

    /// The outline of the part from t0 to t1, as a closed shape.
    private func ribbon(_ t0: CGFloat, _ t1: CGFloat, _ radius: (CGFloat) -> CGFloat) -> Path {
        guard t1 - t0 > 0.004 else { return Path() }
        let n = 28
        var up: [CGPoint] = [], down: [CGPoint] = []
        for i in 0...n {
            let t = t0 + (t1 - t0) * CGFloat(i) / CGFloat(n), p = point(t), q = point(t + 0.01), o = point(t - 0.01)
            let dx = q.x - o.x, dy = q.y - o.y, len = max(0.001, hypot(dx, dy)), r = radius(t)
            up.append(CGPoint(x: p.x + dy / len * r, y: p.y - dx / len * r))
            down.append(CGPoint(x: p.x - dy / len * r, y: p.y + dx / len * r))
        }
        var path = Path()
        path.addLines(up + down.reversed())
        path.closeSubpath()
        return path
    }

    /// A place a little way along it, and how thick it is there: what the selected row narrows into.
    var neck: (CGPoint, CGFloat) {
        let t: CGFloat, r: CGFloat
        switch phase {
        case .oozing: t = min(0.3, max(0, reach.x) * 0.5); r = thickness(t)
        case .held, .thinning: t = 0.3; r = thickness(t)
        case .snapped: t = min(0.3, max(0, left.x) * 0.5); r = half(t, 0, max(0.004, left.x))
        }
        let p = point(t)
        return (p, max(1, min(r, 8 + max(0, p.x - a.x)))) // while it is short, inside the row
    }

    func shape(_ o: LeakOutline) {
        func stretch(_ t0: CGFloat, _ t1: CGFloat, _ radius: (CGFloat) -> CGFloat) {
            guard t1 - t0 > 0.004 else { return }
            let n = 14
            for i in 0..<n {
                let u = t0 + (t1 - t0) * CGFloat(i) / CGFloat(n), v = t0 + (t1 - t0) * CGFloat(i + 1) / CGFloat(n)
                o.line(point(u), point(v), radius(u), radius(v))
            }
        }
        switch phase {
        case .oozing:
            stretch(-0.05, reach.x, thickness)
            let p = point(reach.x), r = 11 + 10 * min(1, reach.x * 2)
            o.line(p, CGPoint(x: p.x, y: p.y + 3), r, r)
        case .held, .thinning: stretch(-0.05, 1.05, thickness)
        case .snapped:
            for (end, len) in [(CGFloat(0), max(0, left.x)), (1, max(0, right.x))] where len > 0.004 {
                let tip = end == 0 ? len : 1 - len
                stretch(min(end, tip), max(end, tip)) { half($0, end, len) }
                let p = point(tip), r = bead(len)
                o.line(p, CGPoint(x: p.x, y: p.y + 4), r, r)
            }
        }
    }

    // Each half pulls back into a bead; the shorter it gets, the fatter, because nothing is lost.
    private func half(_ t: CGFloat, _ end: CGFloat, _ len: CGFloat) -> CGFloat { 2 + Rope.radius * 0.8 * pow(max(0, 1 - abs(t - end) / len), 2.2) }
    private func bead(_ len: CGFloat) -> CGFloat { (5 + 11 * (1 - min(1, len / 0.6))) * min(1, len * 7) }

    /// The same as paths, for the parts that get thinner than the outline's grid.
    func draw(_ add: (Path) -> Void) {
        func blob(_ t: CGFloat, _ r: CGFloat, _ droop: CGFloat = 0) {
            let p = point(t)
            add(Path(ellipseIn: CGRect(x: p.x - r, y: p.y - r + droop, width: r * 2, height: r * 2.1)))
        }
        switch phase {
        case .oozing, .held: break
        case .thinning: add(ribbon(-0.05, 1.05, thickness))
        case .snapped:
            for (end, len) in [(CGFloat(0), max(0, left.x)), (1, max(0, right.x))] where len > 0.004 {
                let tip = end == 0 ? len : 1 - len
                add(ribbon(min(end, tip), max(end, tip)) { half($0, end, len) })
                blob(tip, bead(len), 3)
            }
        }
    }
}

/// A drip that hangs from the frame. Let go, it stretches into a string that thins, snaps and springs back.
struct Drip {
    let at: CGFloat, length: CGFloat, r: CGFloat // at: how far along the bottom edge
    var hang = Spring()
    var pull: CGFloat = 0, speed: CGFloat = 0    // the drop on its way down, still on its string
    var falling = false

    mutating func step(to target: CGFloat, dt: CGFloat) -> (moving: Bool, drop: CGFloat?) {
        if falling {
            // Heavy, but the string holds it back until it gets thin.
            let hold = max(0, 1 - pull / 130)
            speed += (900 * (1 - hold * 0.88) - speed * (1 + 4 * hold)) * dt
            pull += speed * dt
            if pull > 165 {
                let drop = hang.x + pull
                falling = false; hang.x += pull * 0.5; hang.v = -340; pull = 0
                return (true, drop)
            }
            return (true, nil)
        }
        let grow = target > hang.x + 1 && abs(hang.v) < 60
        return (hang.step(to: target, stiffness: grow ? 9 : 85, damping: grow ? 7 : 9, dt: dt, rest: 0.05), nil)
    }

    func shape(_ o: LeakOutline, x: CGFloat, y: CGFloat, sway: CGFloat) {
        let len = hang.x * sway
        guard len > 1.5 else { return }
        let bulb = r * (0.5 + 0.5 * min(1, len / (length * 0.8))), end = y + len + pull
        let waist = falling ? max(0.7, bulb * 0.62 * pow(max(0, 1 - pull / 172), 1.7)) : bulb * 0.62
        o.line(CGPoint(x: x, y: y - 6), CGPoint(x: x, y: end - bulb), bulb * 0.62, waist)
        o.join()
        o.line(CGPoint(x: x, y: max(y - 6, end - bulb * 1.3)), CGPoint(x: x, y: end - bulb * 0.9), bulb * 0.96, bulb)
        o.join(9)
    }

    func draw(x: CGFloat, y: CGFloat, sway: CGFloat, _ add: (Path) -> Void) {
        let len = hang.x * sway
        guard len > 1.5 else { return }
        guard falling else { return } // the outline has it all
        let grown = min(1, len / (length * 0.8)), bulb = r * (0.5 + 0.5 * grown)
        func string(_ from: CGFloat, _ to: CGFloat, top: CGFloat, waist: CGFloat) {
            var p = Path()
            p.move(to: CGPoint(x: x - top, y: from))
            p.addCurve(to: CGPoint(x: x - waist, y: to), control1: CGPoint(x: x - waist, y: from + 3), control2: CGPoint(x: x - waist, y: from + (to - from) * 0.4))
            p.addLine(to: CGPoint(x: x + waist, y: to))
            p.addCurve(to: CGPoint(x: x + top, y: from), control1: CGPoint(x: x + waist, y: from + (to - from) * 0.4), control2: CGPoint(x: x + waist, y: from + 3))
            p.closeSubpath()
            add(p)
        }
        let end = y + len + pull, waist = falling ? max(0.7, bulb * 0.62 * pow(max(0, 1 - pull / 172), 1.7)) : bulb * 0.62
        string(y - 2, end - bulb, top: bulb * 2.2, waist: waist)
        add(Path(ellipseIn: CGRect(x: x - bulb, y: end - bulb * 2.3, width: bulb * 2, height: bulb * 2.5)))
        if falling, pull > 30 { // most of it goes with the drop, a little stays at the root
            let stay = bulb * 0.55 * min(1, (pull - 30) / 60)
            add(Path(ellipseIn: CGRect(x: x - stay, y: y + len * 0.45 - stay, width: stay * 2, height: stay * 2.6)))
        }
    }
}

struct Drop { var x: CGFloat, y: CGFloat, v: CGFloat, r: CGFloat }

/// Some of what covered the picture clings to it and crawls down later, a heavy bead with a thinning trail. In parts of the picture's height.
struct Run {
    let x: CGFloat, r: CGFloat, speed: CGFloat, wait: CGFloat
    var head: CGFloat, tail: CGFloat, age: CGFloat = 0
    mutating func step(_ dt: CGFloat) -> Bool {
        age += dt
        let t = max(0, age - wait)
        // It creeps, stops for a moment and slips on.
        head += speed * dt * min(1, t * 2) * (0.35 + 0.65 * (0.5 + 0.5 * sin(t * 3.1 + x * 20)))
        tail += (head - tail) * dt * (0.5 + t * 0.55)
        return tail < 1.04
    }
}

/// The liquid's movement. It keeps no clock of its own: a display link steps it while something moves and stops when it settles,
/// so a window at rest costs nothing.
final class LeakEngine: NSObject, ObservableObject {
    /// Counts the frames. An object of its own, so that only the views that draw liquid are made again for each one, not the window.
    final class Ticker: ObservableObject { @Published fileprivate(set) var frame = 0 }
    let ticker = Ticker()
    weak var canvas: NSView? // where the liquid is drawn
    private(set) var state = LeakState()
    private(set) var ropes: [Rope] = []
    private(set) var wrap = Flow()
    private(set) var fill = Flow() // a panel: 0 none, 1 open
    private var panelRect = CGRect.zero // of the panel that is open, or was last
    private var panelGoal = CGRect.zero // it glides there when another panel takes over
    private(set) var drips = [Drip(at: 0.645, length: 46, r: 9), Drip(at: 0.803, length: 84, r: 13), Drip(at: 0.921, length: 34, r: 8)]
    /// The ones along the top of an empty window. `at` is a part of its width.
    private(set) var eaves = [(0.067, 34, 10), (0.152, 96, 17), (0.252, 22, 8), (0.335, 62, 13), (0.573, 26, 7.5), (0.682, 84, 15), (0.781, 24, 8), (0.867, 128, 18), (0.944, 48, 11)]
        .map { Drip(at: $0.0, length: $0.1, r: $0.2) }
    private(set) var side = Flow(x: 1) // how much of the sidebar is there
    /// An installer is held over the empty window: the drips reach for it.
    var reaching = false { didSet { if reaching != oldValue { wake() } } }
    private var firstDrop = false
    private(set) var small = false // the name in the liquid leaves room for how far the installation is
    private(set) var drops: [Drop] = []
    private(set) var runs: [Run] = []
    private(set) var bulges: [String: Spring] = [:]
    static let columns = 48
    private(set) var cover = [CGFloat](repeating: 1, count: LeakEngine.columns + 1) // how much of the picture is covered, 1 = as stopped
    private(set) var time: CGFloat = 0
    let outline = LeakOutline()
    private var coverSpeed = [CGFloat](repeating: 0, count: LeakEngine.columns + 1)
    private var dripPending = false, nextDrip: CGFloat = 1.5, started = false
    /// How much faster than thick liquid really is: a window has to answer at once.
    static let pace: CGFloat = 1.9
    private var link: CADisplayLink?
    private var last: CFTimeInterval = 0 // the time shown by the frame before
    private weak var view: NSView?
    private var observers: [(NotificationCenter, NSObjectProtocol)] = []
    var motion: LiquidMotion = .current
    /// With `.clean` there is no liquid to be seen: nothing moves, and machines' windows open and close at once.
    var look = DarkLook.liquid {
        didSet {
            guard look != oldValue else { return }
            if let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing, let (a, b) = ends() { ropes[last].a = a; ropes[last].b = b }
            motionChanged()
            wake()
            ticker.frame += 1
        }
    }
    private func motionChanged() {
        let now = look == .clean ? .off : LiquidMotion.current
        guard motion != now else { return }
        motion = now
        wake()
        notePicture()
    }
    var manual = false // the snapshot renderer steps it itself

    override init() {
        super.init()
        let changed: (Notification) -> Void = { [weak self] _ in self?.motionChanged() }
        observers.append((.default, NotificationCenter.default.addObserver(forName: UserDefaults.didChangeNotification, object: nil, queue: .main, using: changed)))
        let ws = NSWorkspace.shared.notificationCenter
        observers.append((ws, ws.addObserver(forName: NSWorkspace.accessibilityDisplayOptionsDidChangeNotification, object: nil, queue: .main, using: changed)))
        observers.append((.default, NotificationCenter.default.addObserver(forName: NSWindow.didChangeOcclusionStateNotification, object: nil, queue: .main) { [weak self] note in
            guard let self, let w = note.object as? NSWindow, w === self.view?.window else { return }
            self.wake()
            self.notePicture()
        }))
        for name in [NSWindow.didMoveNotification, NSWindow.didMiniaturizeNotification, NSWindow.didDeminiaturizeNotification] {
            observers.append((.default, NotificationCenter.default.addObserver(forName: name, object: nil, queue: .main) { [weak self] note in
                if let self, let w = note.object as? NSWindow, w === self.view?.window { self.notePicture() }
            }))
        }
    }
    deinit { forgetPicture(); link?.invalidate(); for (c, o) in observers { c.removeObserver(o) } }

    private var running: Bool { state.rows.first { $0.id == state.selected }?.running ?? false }
    private var on: Bool { running || state.panel != nil } // there is something on the right to hold on to
    var coverLevel: CGFloat { cover[LeakEngine.columns / 6] } // where the machine's name stands
    var wrapped: CGFloat { wrap.x }
    /// While a system is installed the liquid rises: from under a third of the picture to nearly all of it.
    private var held: CGFloat { state.level.map { (0.365 + 0.58 * CGFloat($0)) / 0.70 } ?? 0 }

    func rowY(_ i: Int) -> CGFloat {
        let dy = state.rows.indices.contains(i) ? (rowOffsets[state.rows[i].id] ?? 0) : 0
        return LeakGeometry.listTop + 4 + LeakGeometry.rowHeight / 2 + CGFloat(i) * LeakGeometry.rowStep - scroll + dy
    }

    /// The part of the selected row that the list shows: its middle and half its height. Nothing once it is scrolled away.
    var pool: (y: CGFloat, half: CGFloat)? {
        if state.panel == .new { return (newY, 18) }
        guard let i = state.rows.firstIndex(where: { $0.id == state.selected }) else { return nil }
        let y = rowY(i), r = LeakGeometry.rowHeight / 2
        let top = max(y - r, LeakGeometry.listTop), bottom = min(y + r, state.geometry.size.height - LeakGeometry.listBottom)
        return bottom - top > 3 ? ((top + bottom) / 2, (bottom - top) / 2) : nil
    }

    private var newY: CGFloat { state.geometry.size.height - LeakGeometry.listBottom / 2 }

    /// The box the liquid makes on the right: the frame round the screen, the panel, or something on the way between them.
    private var body: CGRect {
        let screen = state.geometry.screen.insetBy(dx: -12, dy: -12)
        return running || fill.x <= 0 && state.panel == nil ? mix(screen, panelRect, fill.x) : panelRect
    }
    private func mix(_ a: CGRect, _ b: CGRect, _ t: CGFloat) -> CGRect {
        CGRect(x: a.minX + (b.minX - a.minX) * t, y: a.minY + (b.minY - a.minY) * t, width: a.width + (b.width - a.width) * t, height: a.height + (b.height - a.height) * t)
    }
    /// The panel as far as it has filled: out of the frame round a running machine's screen, or out of the drop where the rope lands.
    var filled: CGRect? {
        guard fill.x > 0.002 else { return nil }
        if wrap.x >= 1 { return mix(state.geometry.screen.insetBy(dx: -12, dy: -12), panelRect, fill.x) }
        let end = ropes.last(where: { $0.phase != .oozing })?.b ?? ropes.last?.b ?? CGPoint(x: panelRect.minX + 16, y: panelRect.midY)
        return mix(CGRect(x: end.x - 12, y: end.y - 12, width: 24, height: 24), panelRect, fill.x)
    }

    /// The ends of the rope: the selected row, kept inside the list, and the nearest place on the frame's left edge.
    private func ends() -> (CGPoint, CGPoint)? {
        let g = state.geometry
        let i = state.rows.firstIndex { $0.id == state.selected }
        guard state.panel == .new || i != nil else { return nil }
        let y = pool?.y ?? (rowY(i ?? 0) < g.size.height / 2 ? LeakGeometry.listTop + 2 : g.size.height - LeakGeometry.listBottom - 2)
        let to = body, low = to.minY + 36
        // In the black sidebar it comes out of the pool under the selected row instead.
        return (CGPoint(x: look == .black ? 190 : LeakGeometry.sidebar - 6, y: y), CGPoint(x: to.minX + 16, y: min(max(y, low), max(low, to.maxY - 36))))
    }

    private var scroll: CGFloat = 0
    private var rowOffsets: [String: CGFloat] = [:]
    /// How far rows are from their places while one is dragged: the pool, the rope and the bulges stay with them.
    /// After a move the offsets stay until update(_:) brings the new order, so nothing is drawn in between.
    func setRowOffsets(_ offsets: [String: CGFloat]) {
        guard offsets != rowOffsets else { return }
        rowOffsets = offsets
        if let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing, let (a, b) = ends() { ropes[last].a = a; ropes[last].b = b }
        canvas?.needsDisplay = true
    }
    /// The list was scrolled. Drawn at once: a rope that trails its machine by a frame looks torn off.
    func scrolled(to y: CGFloat) {
        guard y != scroll else { return }
        scroll = y
        if let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing, let (a, b) = ends() { ropes[last].a = a; ropes[last].b = b }
        canvas?.needsDisplay = true // not through the ticker: this can come in the middle of a layout
    }

    func attach(_ v: NSView) {
        view = v
        DispatchQueue.main.async { [weak self] in self?.wake(); self?.notePicture() } // not while the views are being put together
    }

    /// The display link holds on to the engine, so it has to end with the window.
    func detach(_ v: NSView) { if view === v || view == nil { stop(); view = nil; forgetPicture() } }

    private var noted: (id: String, text: String)?, noting = false
    private func forgetPicture() {
        if let noted { try? FileManager.default.removeItem(at: MachineStore.pictureURL(folder: URL(fileURLWithPath: noted.id))) }
        noted = nil
    }
    /// Writes down where the selected machine's picture is on the screen, soon and once for many changes. The machine's window
    /// grows out of that place and goes back into it (SF_PICTURE). No note without motion or without a window.
    private func notePicture() {
        guard !manual, !noting else { return }
        noting = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
            guard let self else { return }
            self.noting = false
            var new: (id: String, text: String)?
            if self.motion != .off, self.state.panel == nil, let id = self.state.selected, let v = self.view, let w = v.window, w.isVisible, !w.isMiniaturized {
                let s = self.state.geometry.screen // from the top of the view
                let r = w.convertToScreen(v.convert(NSRect(x: s.minX, y: v.isFlipped ? s.minY : v.bounds.height - s.maxY, width: s.width, height: s.height), to: nil))
                new = (id, "\(Int(r.minX)) \(Int(r.minY)) \(Int(r.width)) \(Int(r.height)) \(getpid())\n")
            }
            guard new?.id != self.noted?.id || new?.text != self.noted?.text else { return }
            func url(_ id: String) -> URL { MachineStore.pictureURL(folder: URL(fileURLWithPath: id)) }
            if let old = self.noted, old.id != new?.id { try? FileManager.default.removeItem(at: url(old.id)) }
            if let new {
                try? FileManager.default.createDirectory(at: Paths.runDir, withIntermediateDirectories: true)
                try? new.text.write(to: url(new.id), atomically: true, encoding: .utf8)
            }
            self.noted = new
        }
    }

    func update(_ new: LeakState) {
        guard new != state || !started else { return }
        let old = state
        state = new
        if old.rows.map(\.id) != new.rows.map(\.id) { rowOffsets = [:] }
        guard new.geometry.size.width > 0 else { return }
        notePicture()
        if let p = new.panel { panelGoal = p == .new ? new.geometry.tallPanel : new.geometry.panel }
        if old.panel == nil || old.geometry != new.geometry || fill.x < 0.02 { panelRect = panelGoal }
        if started, old.selected != new.selected { runs = [] } // another picture
        if !started || old.geometry.size.width == 0 { started = true; settle(); welcome(); return }
        if old.source != new.source, on, wrap.x > 0.3 || fill.x > 0.3, let last = ropes.indices.last, let (a, b) = ends() {
            ropes[last].letGo()          // the old one stretches and snaps while a new one oozes out
            ropes.append(Rope(a: a, b: b))
        } else if let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing, let (a, b) = ends(), old.source == new.source {
            ropes[last].a = a; ropes[last].b = b // scrolled or resized: stay attached
        }
        wake()
    }

    /// Opened without any machines: the liquid runs down from the top.
    private func welcome() {
        guard state.empty, !manual, motion != .off else { return }
        for i in eaves.indices { eaves[i].hang = Spring() }
        firstDrop = true
        wake()
    }

    /// For the snapshot renderer: shows the selected machine as running or stopped, whatever it is.
    func pretend(running: Bool) {
        state.rows = state.rows.map { .init(id: $0.id, running: $0.id == state.selected ? running : $0.running) }
    }

    func pretend(panel: LeakState.Panel?) {
        state.panel = panel
        if let panel { panelGoal = panel == .new ? state.geometry.tallPanel : state.geometry.panel; panelRect = panelGoal }
    }

    /// Straight to how things end up, without the way there.
    func settle() {
        let on = running
        cover = cover.map { _ in on ? held : 1 }
        small = on && state.level != nil
        side = Flow(x: state.empty ? 0 : 1)
        for i in eaves.indices { eaves[i].hang = Spring(x: state.empty ? eaves[i].length : 0); eaves[i].falling = false; eaves[i].pull = 0; eaves[i].speed = 0 }
        firstDrop = false
        coverSpeed = coverSpeed.map { _ in 0 }
        wrap = Flow(x: on ? 1 : 0)
        fill = Flow(x: state.panel == nil ? 0 : 1)
        panelRect = panelGoal
        ropes = []
        if self.on, let (a, b) = ends() {
            var r = Rope(a: a, b: b)
            r.phase = .held; r.reach.x = 1; r.sag.x = 3
            ropes = [r]
        }
        for i in drips.indices { drips[i].hang = Spring(x: on && state.panel == nil ? dripLength(i) : 0); drips[i].falling = false; drips[i].pull = 0; drips[i].speed = 0 }
        drops = []; runs = []; dripPending = false
        bulges = [:]
        for r in state.rows { bulges[r.id] = Spring(x: r.running && r.id != state.source ? 1 : 0) }
        ticker.frame += 1
    }

    /// Shorter where the row of buttons runs under it.
    private func dripLength(_ i: Int) -> CGFloat {
        let d = drips[i]
        return d.at * state.geometry.screen.width < 590 ? min(d.length, 24) : d.length
    }

    private var visible: Bool { view?.window?.occlusionState.contains(.visible) ?? false }

    func wake() {
        guard started, !manual else { return }
        guard motion != .off, visible, let view else { stop(); settle(); return }
        if link == nil {
            let l = view.displayLink(target: self, selector: #selector(tick(_:)))
            l.add(to: .main, forMode: .common)
            link = l
        }
        link?.preferredFrameRateRange = motion == .always ? CAFrameRateRange(minimum: 30, maximum: 60, preferred: 60) : CAFrameRateRange(minimum: 60, maximum: 120, preferred: 120)
    }

    private func stop() { link?.invalidate(); link = nil; last = 0 }

    @objc private func tick(_ l: CADisplayLink) {
        // By the time that went by, not by the frame rate: a frame that comes late must not slow the liquid down.
        let dt = l.targetTimestamp - (last > 0 ? last : l.timestamp)
        last = l.targetTimestamp
        if !step(CGFloat(min(0.1, max(0.002, dt)))) { stop() }
    }

    /// Moves everything on by this many seconds. False once it is all at rest.
    @discardableResult
    func step(_ seconds: CGFloat) -> Bool {
        let dt = seconds * LeakEngine.pace
        var moving = false
        let n = max(1, Int((dt / 0.0085).rounded(.up)))
        for _ in 0..<n { moving = advance(dt / CGFloat(n)) }
        ticker.frame += 1
        return moving || motion == .always
    }

    private func advance(_ dt: CGFloat) -> Bool {
        time += dt
        var moving = false
        let on = running, g = state.geometry
        // Starting: the picture drains, the rope leaves the sidebar, the frame closes, each before the last is done. Stopping is the way back.
        let average = cover.reduce(0, +) / CGFloat(cover.count)
        moving = pour(to: on ? held : wrap.x < 0.92 ? 1 : average, dt) || moving
        if on, state.level != nil { small = true } else if !on || average < 0.02 { small = false }
        if side.step(to: state.empty ? 0 : 1, speed: 3, dt: dt, inertia: 10) { moving = true }
        if state.empty || eaves.contains(where: { $0.hang.x != 0 || $0.falling }) {
            for i in eaves.indices {
                let r = eaves[i].step(to: state.empty ? eaves[i].length * (reaching ? 1.5 : 1) : 0, dt: dt)
                moving = r.moving || moving
                if let drop = r.drop {
                    let x = g.size.width * eaves[i].at
                    drops.append(Drop(x: x, y: LeakGeometry.top + drop, v: 330, r: eaves[i].r * 0.95))
                    drops.append(Drop(x: x + 0.6, y: LeakGeometry.top + drop - 40, v: 200, r: 2.8))
                }
            }
            if firstDrop, state.empty, eaves[7].hang.x > eaves[7].length * 0.93 { firstDrop = false; eaves[7].falling = true; eaves[7].speed = 0; moving = true }
            if motion == .always, state.empty {
                nextDrip -= dt
                if nextDrip < 0 { nextDrip = .random(in: 2.5...6); let i = Int.random(in: 0..<eaves.count); if !eaves[i].falling, eaves[i].hang.x > eaves[i].length * 0.9 { eaves[i].falling = true; eaves[i].speed = 0 } }
            }
        }
        if on, state.level == nil, average > 0.8, runs.isEmpty, coverSpeed[0] < -0.05 {
            runs = [(0.09, 9, 0.52, 0, 0.40), (0.21, 5, 0.40, 0.25, 0.47), (0.45, 11, 0.60, 0.1, 0.38), (0.63, 6, 0.36, 0.3, 0.52), (0.87, 10, 0.48, 0.15, 0.43)]
                .map { Run(x: $0.0, r: $0.1, speed: $0.2, wait: $0.3 + 0.25, head: $0.4, tail: $0.4 - 0.03) }
        }
        if !on, average > 0.6 { runs = [] } // under the liquid again
        for i in runs.indices { if runs[i].step(dt) { moving = true } }
        runs.removeAll { $0.tail >= 1.04 }
        let held = ropes.last.map { $0.phase == .held || $0.phase == .oozing && $0.reach.x > 0.8 } ?? false
        let open = state.panel != nil
        if self.on, side.x > 0.7, open || average < 0.85 || state.level != nil, !(ropes.last.map { $0.phase == .held || $0.phase == .oozing } ?? false), let (a, b) = ends() {
            ropes.append(Rope(a: a, b: b)); moving = true
        }
        if !self.on, wrap.x < 0.6, fill.x < 0.3, let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing { ropes[last].letGo(); moving = true }
        let close: CGFloat = on ? (held || wrap.x > 0.3 ? 1 : wrap.x) : 0
        if wrap.step(to: close, speed: on ? 1.15 : 1.7, dt: dt) { moving = true }
        if panelRect != panelGoal {
            panelRect = mix(panelRect, panelGoal, 1 - exp(-dt * 16))
            if abs(panelRect.height - panelGoal.height) < 0.5 { panelRect = panelGoal }
            moving = true
        }
        // A panel is waited for: it fills quickly, and as soon as the rope is nearly there.
        let landed = held || (ropes.last.map { $0.phase == .oozing && $0.reach.x > 0.55 } ?? false)
        if fill.step(to: open ? (landed || fill.x > 0 || wrap.x > 0.3 ? 1 : 0) : 0, speed: 3.4, dt: dt, inertia: 12) { moving = true }
        if let last = ropes.indices.last, ropes[last].phase == .held || ropes[last].phase == .oozing, self.on, let (a, b) = ends() { ropes[last].a = a; ropes[last].b = b }
        for i in ropes.indices {
            var snapped = false
            moving = ropes[i].step(ropes[i].phase == .oozing && open ? dt * 2.2 : dt, snapped: &snapped) || moving
            if snapped { // the beads on the string have nothing left to hold on to
                for (t, r) in [(CGFloat(0.50), CGFloat(3.4)), (0.57, 5.2), (0.66, 2.6)] {
                    let p = ropes[i].point(t)
                    drops.append(Drop(x: p.x, y: p.y, v: -30 + 20 * r, r: r))
                }
            }
        }
        ropes.removeAll { $0.gone }

        let full = wrap.x > 0.9
        if on, wrap.x < 0.5 { dripPending = true }
        for i in drips.indices {
            let r = drips[i].step(to: on && full && !open ? dripLength(i) : 0, dt: dt)
            moving = r.moving || moving
            if let drop = r.drop {
                let x = g.screen.minX + g.screen.width * drips[i].at, y = g.screen.maxY + 10
                drops.append(Drop(x: x, y: y + drop, v: 330, r: drips[i].r * 0.95))
                drops.append(Drop(x: x + 0.6, y: y + drop - 34, v: 210, r: 2.6)) // what the string leaves behind
                drops.append(Drop(x: x - 0.4, y: y + drop - 52, v: 150, r: 1.7))
            }
        }
        if dripPending, full, !open, drips[1].hang.x > dripLength(1) * 0.93 { dripPending = false; drips[1].falling = true; drips[1].speed = 0; moving = true }
        if motion == .always, on, full, !open {
            nextDrip -= dt
            if nextDrip < 0 { nextDrip = .random(in: 2.5...6); let i = Int.random(in: 0..<drips.count); if !drips[i].falling, drips[i].hang.x > dripLength(i) * 0.9 { drips[i].falling = true; drips[i].speed = 0 } }
        }
        for i in drops.indices { drops[i].v += 1500 * dt; drops[i].y += drops[i].v * dt }
        drops.removeAll { $0.y > g.size.height + 60 }
        if !drops.isEmpty { moving = true }

        for r in state.rows {
            var s = bulges[r.id] ?? Spring()
            let out = r.running && r.id != state.source
            if s.step(to: out ? 1 : 0, stiffness: out ? 14 : 40, damping: out ? 5 : 9, dt: dt, rest: 0.004) { moving = true }
            bulges[r.id] = s
        }
        if bulges.count > state.rows.count { bulges = bulges.filter { k, _ in state.rows.contains { $0.id == k } } }
        return moving
    }

    /// The liquid over the picture, column by column. Each clings to the glass a little differently and drags its neighbours along,
    /// so it slides off in tongues and levels out.
    private func pour(to target: CGFloat, _ dt: CGFloat) -> Bool {
        var moving = false
        let n = LeakEngine.columns
        for i in 0...n {
            let u = CGFloat(i)
            let cling = 0.5 + 0.5 * sin(u * 0.61 + 1.3) * sin(u * 0.23 + 0.4) // 0 slippery, 1 sticky
            let gap = target - cover[i]
            let want = max(-1.5, min(1.5, gap * 5)) * (1.25 - 0.85 * cling)
            coverSpeed[i] += (want - coverSpeed[i]) * min(1, dt * 6)
        }
        let old = cover
        for i in 0...n {
            let l = old[max(0, i - 1)], r = old[min(n, i + 1)]
            cover[i] = old[i] + coverSpeed[i] * dt + (l + r - 2 * old[i]) * min(0.4, dt * 14)
            if abs(coverSpeed[i]) > 0.004 || abs(target - cover[i]) > 0.002 { moving = true }
        }
        if !moving { for i in 0...n { cover[i] = target; coverSpeed[i] = 0 } }
        return moving
    }

    /// The surface over a picture of this size: the y of each column, from the top.
    func surface(_ size: CGSize) -> [CGPoint] {
        let n = LeakEngine.columns
        return (0...n).map { i in
            let u = CGFloat(i) / CGFloat(n), swell = motion == .always ? time : 0
            let wave = 4 * sin(u * 5.8 + 0.6 + swell * 0.9) + 2.4 * sin(u * 13.3 - swell * 0.7)
            return CGPoint(x: u * size.width, y: size.height * (1.045 - 0.70 * cover[i]) + wave)
        }
    }

    func sway(_ i: Int) -> CGFloat { motion == .always ? 1 + 0.12 * sin(time * 1.1 + CGFloat(i) * 2.1) : 1 }
}

/// The outline of all the liquid as one smooth curve. Every part gives its distance to each point of a coarse grid; where two parts
/// come close the distances are blended, which rounds the corner between them the way surface tension does. The curve is then traced
/// where the distance is zero and filled as an ordinary path, so its edge is as sharp as text on any screen.
final class LeakOutline {
    private let step: CGFloat = 3, reach: CGFloat = 34 // reach: how far apart two parts can pull at each other
    private var cols = 0, rows = 0, left: CGFloat = 0, top: CGFloat = 0
    // Plain memory: with arrays, most of the time went into checking every access.
    private var field = UnsafeMutablePointer<Float>.allocate(capacity: 1), part = UnsafeMutablePointer<Float>.allocate(capacity: 1)
    private var next = UnsafeMutablePointer<Int32>.allocate(capacity: 1)
    private var box = (x0: 0, y0: 0, x1: -1, y1: -1)

    deinit { field.deallocate(); part.deallocate(); next.deallocate() }

    /// Starts with the sidebar alone, whose right edge is at `edge`, or with nothing at all.
    func begin(_ size: CGSize, edge: CGFloat, empty: Bool = false) {
        left = edge - 14; top = -12
        let c = max(4, Int((size.width + 12 - left) / step) + 2), r = max(4, Int((size.height + 12 - top) / step) + 2)
        if c != cols || r != rows {
            cols = c; rows = r
            field.deallocate(); part.deallocate(); next.deallocate()
            field = .allocate(capacity: c * r); part = .allocate(capacity: c * r); next = .allocate(capacity: c * r * 2)
            part.initialize(repeating: .infinity, count: c * r); next.initialize(repeating: -1, count: c * r * 2)
        }
        for x in 0..<cols { field[x] = empty ? 1000 : Float(left + CGFloat(x) * step - edge) }
        for y in 1..<rows { (field + y * cols).update(from: field, count: cols) }
    }

    private func range(_ r: CGRect) -> (Int, Int, Int, Int) {
        (max(0, Int((r.minX - left) / step)), max(0, Int((r.minY - top) / step)),
         min(cols - 1, Int((r.maxX - left) / step) + 1), min(rows - 1, Int((r.maxY - top) / step) + 1))
    }

    private func mark(_ b: (Int, Int, Int, Int)) {
        if box.x1 < box.x0 { box = (b.0, b.1, b.2, b.3) }
        else { box = (min(box.x0, b.0), min(box.y0, b.1), max(box.x1, b.2), max(box.y1, b.3)) }
    }

    /// Adds a thick line whose radius goes from ra to rb to the current part.
    func line(_ a: CGPoint, _ b: CGPoint, _ ra: CGFloat, _ rb: CGFloat) {
        let m = max(ra, rb) + reach
        let g = range(CGRect(x: min(a.x, b.x) - m, y: min(a.y, b.y) - m, width: abs(a.x - b.x) + 2 * m, height: abs(a.y - b.y) + 2 * m))
        guard g.0 <= g.2, g.1 <= g.3 else { return }
        mark(g)
        let ax = Float(a.x), ay = Float(a.y), dx = Float(b.x - a.x), dy = Float(b.y - a.y), l = dx * dx + dy * dy, r0 = Float(ra), dr = Float(rb - ra)
        let x0 = Float(left), y0 = Float(top), s = Float(step), part = part, cols = cols
        for y in g.1...g.3 {
            let py = y0 + Float(y) * s - ay
            for x in g.0...g.2 {
                let px = x0 + Float(x) * s - ax, t = l > 0 ? min(1, max(0, (px * dx + py * dy) / l)) : 0
                let ex = px - dx * t, ey = py - dy * t, d = (ex * ex + ey * ey).squareRoot() - r0 - dr * t
                let i = y * cols + x
                if d < part[i] { part[i] = d }
            }
        }
    }

    /// Adds a filled rounded rectangle to the current part.
    func rounded(_ r: CGRect, _ radius: CGFloat) {
        let g = range(r.insetBy(dx: -reach, dy: -reach))
        guard g.0 <= g.2, g.1 <= g.3 else { return }
        mark(g)
        let hx = Float(r.width / 2 - radius), hy = Float(r.height / 2 - radius), rr = Float(radius)
        for y in g.1...g.3 {
            let qy = abs(Float(top + CGFloat(y) * step - r.midY)) - hy
            for x in g.0...g.2 {
                let qx = abs(Float(left + CGFloat(x) * step - r.midX)) - hx, ox = max(qx, 0), oy = max(qy, 0)
                let d = (ox * ox + oy * oy).squareRoot() + min(max(qx, qy), 0) - rr, i = y * cols + x
                if d < part[i] { part[i] = d }
            }
        }
    }

    /// Joins the current part to the rest: the further it reaches, the rounder the corner.
    func join(_ reach: CGFloat = 34) {
        guard box.x0 <= box.x1 else { return }
        let k = Float(reach), part = part, field = field, cols = cols
        for y in box.y0...box.y1 {
            for x in box.x0...box.x1 {
                let i = y * cols + x, d = part[i]
                if d == .infinity { continue }
                let f = field[i], h = max(0, k - abs(f - d))
                field[i] = min(f, d) - h * h / (4 * k)
                part[i] = .infinity
            }
        }
        box = (0, 0, -1, -1)
    }

    /// Traces the zero line. Each crossed grid edge is one point, numbered 2 * cell for the edge to the right and + 1 for the one down.
    func path() -> Path {
        let field = field, next = next, cols = cols, rows = rows, step = step, left = left, top = top
        for x in 0..<cols { field[x] = max(field[x], 1); field[(rows - 1) * cols + x] = max(field[(rows - 1) * cols + x], 1) }
        for y in 0..<rows { field[y * cols] = max(field[y * cols], 1); field[y * cols + cols - 1] = max(field[y * cols + cols - 1], 1) } // closed at the border
        var starts: [Int32] = []
        for y in 0..<(rows - 1) {
            for x in 0..<(cols - 1) {
                let i = y * cols + x
                let a = field[i] < 0, b = field[i + 1] < 0, c = field[i + cols + 1] < 0, d = field[i + cols] < 0
                if a == b, b == c, c == d { continue }
                let up = 2 * i, right = 2 * (i + 1) + 1, down = 2 * (i + cols), side = 2 * i + 1
                func go(_ p: Int, _ q: Int) { next[p] = Int32(q); starts.append(Int32(p)) } // the liquid on the right
                switch (a, b, c, d) {
                case (true, false, false, false): go(up, side)
                case (false, true, false, false): go(right, up)
                case (false, false, true, false): go(down, right)
                case (false, false, false, true): go(side, down)
                case (true, true, false, false): go(right, side)
                case (false, true, true, false): go(down, up)
                case (false, false, true, true): go(side, right)
                case (true, false, false, true): go(up, down)
                case (true, true, true, false): go(down, side)
                case (true, true, false, true): go(right, down)
                case (true, false, true, true): go(up, right)
                case (false, true, true, true): go(side, up)
                case (true, false, true, false): go(up, side); go(down, right)
                default: go(right, up); go(side, down)
                }
            }
        }
        func point(_ e: Int32) -> CGPoint {
            let i = Int(e) / 2, x = i % cols, y = i / cols, down = e & 1 == 1
            let f = field[i], g = field[down ? i + cols : i + 1], t = CGFloat(f / (f - g))
            return CGPoint(x: left + (CGFloat(x) + (down ? 0 : t)) * step, y: top + (CGFloat(y) + (down ? t : 0)) * step)
        }
        var out = Path(), loop: [CGPoint] = []
        for s in starts where next[Int(s)] >= 0 {
            loop.removeAll(keepingCapacity: true)
            var e = s
            while next[Int(e)] >= 0 { loop.append(point(e)); let n = next[Int(e)]; next[Int(e)] = -1; e = n }
            // Points that nearly coincide say nothing about the direction of the edge.
            var line: [CGPoint] = []
            for p in loop where line.isEmpty || hypot(p.x - line[line.count - 1].x, p.y - line[line.count - 1].y) > step * 0.45 { line.append(p) }
            while line.count > 3, hypot(line[0].x - line[line.count - 1].x, line[0].y - line[line.count - 1].y) <= step * 0.45 { line.removeLast() }
            let n = line.count
            guard n > 2 else { continue }
            // A curve through every point. Rounding the corners instead would cut a little off, and differently wherever the liquid
            // is on the grid: a moving edge would shiver.
            var lean = [CGVector](repeating: .zero, count: n)
            for i in 0..<n {
                let a = line[(i + n - 1) % n], b = line[i], c = line[(i + 1) % n]
                let la = max(0.001, hypot(b.x - a.x, b.y - a.y)), lb = max(0.001, hypot(c.x - b.x, c.y - b.y))
                let x = (b.x - a.x) / la * lb + (c.x - b.x) / lb * la, y = (b.y - a.y) / la * lb + (c.y - b.y) / lb * la, l = max(0.001, hypot(x, y))
                lean[i] = CGVector(dx: x / l, dy: y / l)
            }
            out.move(to: line[0])
            for i in 0..<n {
                let k = (i + 1) % n, p = line[i], q = line[k], h = hypot(q.x - p.x, q.y - p.y) * 0.345
                out.addCurve(to: q, control1: CGPoint(x: p.x + lean[i].dx * h, y: p.y + lean[i].dy * h), control2: CGPoint(x: q.x - lean[k].dx * h, y: q.y - lean[k].dy * h))
            }
            out.closeSubpath()
        }
        return out
    }
}

/// Fills paths with liquid through Core Graphics, about a millisecond for the whole window. The snapshots of the window are made the
/// same way, so they show the very edges that are on screen.
struct LiquidSurface: NSViewRepresentable {
    let frame: Int // redraws when it changes
    var made: ((NSView) -> Void)? = nil
    let paint: (CGContext, CGSize) -> Void

    final class Surface: NSView {
        var paint: ((CGContext, CGSize) -> Void)?
        var drawn = -1
        override var isFlipped: Bool { true }
        override var isOpaque: Bool { false }
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func isAccessibilityElement() -> Bool { false }
        override func makeBackingLayer() -> CALayer {
            let l = super.makeBackingLayer()
            l.contentsFormat = .RGBA8Uint // two flat colours need no more, also on a wide colour screen
            return l
        }
        override func draw(_ dirty: NSRect) {
            guard let c = NSGraphicsContext.current?.cgContext else { return }
            c.setFillColor(LeakColor.hex(0xF7F3EA).cgColor)
            c.setShouldAntialias(true)
            c.setStrokeColor(LeakColor.hex(0xF7F3EA).withAlphaComponent(0.4).cgColor)
            c.setLineWidth(1.5 / max(1, window?.backingScaleFactor ?? 2))
            paint?(c, bounds.size)
        }
    }
    /// Cream on near black is a hard edge even smoothed over one pixel: a faint line round the shape spreads it over two.
    static func fill(_ p: CGPath, _ c: CGContext) {
        c.addPath(p)
        c.drawPath(using: .fillStroke)
    }
    func makeNSView(context: Context) -> Surface {
        let v = Surface()
        v.wantsLayer = true
        v.layerContentsRedrawPolicy = .duringViewResize
        made?(v)
        return v
    }
    func updateNSView(_ v: Surface, context: Context) {
        v.paint = paint
        if v.drawn != frame { v.drawn = frame; v.needsDisplay = true }
    }
}

/// Draws the liquid under everything else in the window: the outline, and on top the strings that are too thin for its grid.
struct LeakCanvas: View {
    let engine: LeakEngine
    @ObservedObject private var ticker: LeakEngine.Ticker
    init(engine: LeakEngine) { self.engine = engine; ticker = engine.ticker }

    var body: some View {
        LiquidSurface(frame: ticker.frame, made: { [engine] in engine.canvas = $0 }) { [engine] ctx, size in
            func fill(_ p: Path) { LiquidSurface.fill(p.cgPath, ctx) }
            let o = engine.outline
            let black = engine.look == .black
            let side = min(1, max(0, engine.side.x)), edge = LeakGeometry.sidebar * side, bare = black || side < 1
            if !black, edge > 6 { ctx.fill(CGRect(x: 0, y: 0, width: edge - 4, height: size.height)) }
            o.begin(size, edge: bare ? 8 : LeakGeometry.sidebar, empty: bare)
            if side < 1 { eaves(o, size, side, black) }
            frame(o)
            for r in engine.ropes { r.shape(o); o.join() }
            if black, side > 0.7 { pool(o) }
            let s = engine.state.geometry.screen
            let dripping = engine.fill.x < 0.02 // a panel takes them in
            if dripping { for (i, d) in engine.drips.enumerated() {
                d.shape(o, x: s.minX + s.width * d.at, y: s.maxY + 10, sway: engine.sway(i))
            } }
            if !black, side >= 1 { bulges(o, size) }
            fill(o.path())
            if side < 1 { for (i, d) in engine.eaves.enumerated() { d.draw(x: size.width * d.at, y: LeakGeometry.top * (1 - side), sway: engine.sway(i), fill) } }
            for r in engine.ropes { r.draw(fill) }
            if dripping { for (i, d) in engine.drips.enumerated() { d.draw(x: s.minX + s.width * d.at, y: s.maxY + 10, sway: engine.sway(i), fill) } }
            for d in engine.drops {
                let long = 1 + min(0.7, abs(d.v) / 1600)
                fill(Path(ellipseIn: CGRect(x: d.x - d.r, y: d.y - d.r * long, width: d.r * 2, height: d.r * 2 * long)))
            }
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    /// The window without machines: liquid along the top with drips on it. With the first machine it goes, and the sidebar comes.
    private func eaves(_ o: LeakOutline, _ size: CGSize, _ side: CGFloat, _ black: Bool) {
        if !black, side > 0.02 { o.rounded(CGRect(x: -60, y: -60, width: 60 + LeakGeometry.sidebar * side, height: size.height + 120), 4); o.join() }
        let y = LeakGeometry.top * (1 - side)
        guard y > 1 else { return }
        o.rounded(CGRect(x: -60, y: -60, width: size.width + 120, height: 60 + y), 4); o.join()
        for (i, d) in engine.eaves.enumerated() { d.shape(o, x: size.width * d.at, y: y, sway: engine.sway(i)) }
    }

    /// The liquid runs round the screen both ways from where the rope lands, each arm behind a thick front.
    private func frame(_ o: LeakOutline) {
        let w = min(1, engine.wrapped), screen = engine.state.geometry.screen
        if let r = engine.filled {
            o.rounded(r, min(26, min(r.width, r.height) / 2)); o.join()
            if w >= 1 { return }
        }
        guard w > 0.005, let end = engine.ropes.last(where: { $0.phase != .oozing })?.b ?? engine.ropes.last?.b else { return }
        if w >= 1 { o.rounded(screen.insetBy(dx: -12, dy: -12), 20); o.join(); return }
        let r = screen.insetBy(dx: -4, dy: -4), c: CGFloat = 14
        // Clockwise from where the rope lands: the corners, and the length up to each.
        var way = [CGPoint(x: r.minX, y: end.y)]
        for (center, from) in [(CGPoint(x: r.minX + c, y: r.minY + c), CGFloat.pi), (CGPoint(x: r.maxX - c, y: r.minY + c), 1.5 * .pi),
                               (CGPoint(x: r.maxX - c, y: r.maxY - c), 0), (CGPoint(x: r.minX + c, y: r.maxY - c), 0.5 * .pi)] {
            for i in 0...4 { let a = from + CGFloat(i) / 4 * .pi / 2; way.append(CGPoint(x: center.x + c * cos(a), y: center.y + c * sin(a))) }
        }
        way.append(way[0])
        var length = [CGFloat(0)]
        for i in 1..<way.count { length.append(length[i - 1] + hypot(way[i].x - way[i - 1].x, way[i].y - way[i - 1].y)) }
        let total = length[length.count - 1], arm = total * w / 2
        func at(_ d: CGFloat) -> CGPoint {
            let i = max(1, length.firstIndex { $0 >= d } ?? length.count - 1), t = (d - length[i - 1]) / max(0.001, length[i] - length[i - 1])
            return CGPoint(x: way[i - 1].x + (way[i].x - way[i - 1].x) * t, y: way[i - 1].y + (way[i].y - way[i - 1].y) * t)
        }
        // Behind the fronts it is still thick in places, and levels out as they meet.
        let lumps = min(1, (1 - w) * 4), front = 8 + 10 * min(1, w * 6) * min(1, (1 - w) * 5)
        func thick(_ d: CGFloat) -> CGFloat {
            let back = arm - d, wave = sin(d / 47) * sin(d / 19 + 1)
            let head = back < 60 ? pow(1 - back / 60, 2) * (front - 8) : 0
            return 8 + max(0, 3.5 * wave * lumps * min(1, d / 60)) + head
        }
        let n = max(1, Int(arm / 11))
        for i in 0..<n {
            let d0 = arm * CGFloat(i) / CGFloat(n), d1 = arm * CGFloat(i + 1) / CGFloat(n)
            o.line(at(d0), at(d1), thick(d0), thick(d1))
            o.line(at(total - d0), at(total - d1), thick(d0), thick(d1))
        }
        o.join()
    }

    /// In the black sidebar the selected machine lies in a pool of its own, fat and uneven where it starts, and the rope runs out of
    /// it: one piece, wherever the list is scrolled. At the ends of the list it is squeezed flat.
    private func pool(_ o: LeakOutline) {
        guard let (y, half) = engine.pool else { return }
        let k = half / 23
        func at(_ x: CGFloat, _ dy: CGFloat) -> CGPoint { CGPoint(x: x, y: y + dy * k) }
        let line: [(CGPoint, CGFloat)] = [(at(30, 0.8), 25.4 * k), (at(50, 1.2), 23.4 * k), (at(78, 0.6), 21.6 * k), (at(108, -0.4), 21.8 * k), (at(140, 0), 22.8 * k), (at(175, 0), 22.6 * k)]
        for i in 1..<line.count { o.line(line[i - 1].0, line[i].0, line[i - 1].1, line[i].1) }
        if let rope = engine.ropes.last, abs(rope.a.y - y) < 1 { // not another row's, still snapping
            let (end, thin) = rope.neck
            o.line(line[line.count - 1].0, end, line[line.count - 1].1, min(thin, 8 + 40 * k))
        }
        o.join(4)
    }

    /// The other running machines push out of the sidebar beside their names.
    private func bulges(_ o: LeakOutline, _ size: CGSize) {
        for (i, row) in engine.state.rows.enumerated() {
            let b = max(0, engine.bulges[row.id]?.x ?? 0), y = engine.rowY(i)
            guard b > 0.03, y > LeakGeometry.listTop + 8, y < size.height - LeakGeometry.listBottom - 12 else { continue }
            let x = LeakGeometry.sidebar + (2 + 10 * engine.sway(i)) * b
            o.line(CGPoint(x: LeakGeometry.sidebar - 12, y: y), CGPoint(x: x, y: y + 5), 10 * b, 11 * b)
            o.join()
        }
    }
}

/// Lies behind the list of machines and tells the engine whenever it is scrolled. SwiftUI's own reports come late, or not at all
/// while the list bounces.
struct ScrollWatch: NSViewRepresentable {
    let engine: LeakEngine
    final class Probe: NSView {
        var engine: LeakEngine?
        private var observer: NSObjectProtocol?
        override var isFlipped: Bool { true }
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            stop()
            guard window != nil, let clip = enclosingScrollView?.contentView else { return }
            clip.postsBoundsChangedNotifications = true
            observer = NotificationCenter.default.addObserver(forName: NSView.boundsDidChangeNotification, object: clip, queue: nil) { [weak self] _ in self?.tell() }
            DispatchQueue.main.async { [weak self] in self?.tell() }
        }
        private func tell() {
            guard let s = enclosingScrollView else { return }
            let r = convert(bounds, to: s)
            engine?.scrolled(to: s.isFlipped ? -r.minY : r.maxY - s.bounds.height)
        }
        func stop() { if let observer { NotificationCenter.default.removeObserver(observer) }; observer = nil }
        deinit { stop() }
    }
    func makeNSView(context: Context) -> Probe { let v = Probe(); v.engine = engine; return v }
    func updateNSView(_ v: Probe, context: Context) {}
}

/// Hands the engine a view of the window, for its display link and to know when it is covered, and names the window after the
/// selected machine (not shown, but the Window menu and VoiceOver use it).
struct LeakClock: NSViewRepresentable {
    let engine: LeakEngine
    let title: String
    final class Probe: NSView {
        var engine: LeakEngine?
        var title = "" { didSet { window?.title = title } }
        override func viewDidMoveToWindow() {
            DispatchQueue.main.async { [weak self] in if let self { self.window?.title = self.title } } // the window gets its first title after this
            super.viewDidMoveToWindow(); if window != nil { engine?.attach(self) } else { engine?.detach(self) }
        }
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
    }
    func makeNSView(context: Context) -> Probe { let v = Probe(); v.engine = engine; v.title = title; return v }
    func updateNSView(_ v: Probe, context: Context) { if v.title != title { v.title = title } }
    static func dismantleNSView(_ v: Probe, coordinator: ()) { v.engine?.detach(v) }
}

/// The liquid over a stopped machine's picture, with the machine's name standing in it.
struct LeakCover: View {
    let engine: LeakEngine
    @ObservedObject private var ticker: LeakEngine.Ticker
    let name: String
    let detail: String
    init(engine: LeakEngine, name: String, detail: String) { self.engine = engine; ticker = engine.ticker; self.name = name; self.detail = detail }

    var body: some View {
        GeometryReader { geo in
            let level = geo.size.height * (1.045 - 0.70 * engine.coverLevel), k = min(1, geo.size.width / 760), small = engine.small
            ZStack(alignment: .topLeading) {
                LiquidSurface(frame: ticker.frame) { [engine] ctx, size in
                    let line = engine.surface(size)
                    let p = CGMutablePath()
                    p.move(to: CGPoint(x: -2, y: size.height + 30))
                    p.addLine(to: CGPoint(x: -2, y: line[0].y))
                    for i in 1..<line.count { // through the middles, so tongues come out round
                        p.addQuadCurve(to: CGPoint(x: (line[i - 1].x + line[i].x) / 2, y: (line[i - 1].y + line[i].y) / 2), control: line[i - 1])
                    }
                    p.addLine(to: CGPoint(x: size.width + 2, y: line[line.count - 1].y))
                    p.addLine(to: CGPoint(x: size.width + 2, y: size.height + 30))
                    p.closeSubpath()
                    LiquidSurface.fill(p, ctx)
                    for r in engine.runs {
                        var t = Path()
                        trail(r, size, &t)
                        LiquidSurface.fill(t.cgPath, ctx)
                    }
                }
                VStack(alignment: .leading, spacing: (small ? 4 : 10) * k) {
                    Text(name).font(.system(size: (small ? 60 : 96) * k, weight: .bold)).tracking((small ? -2.4 : -4.2) * k).lineLimit(1).minimumScaleFactor(0.35)
                    Text(detail).font(.system(size: max(13, 18 * k))).lineLimit(small ? 1 : 2).padding(.leading, small ? 2 : 4).monospacedDigit()
                }
                .foregroundStyle(LeakColor.ink)
                .frame(width: max(0, geo.size.width - 68 * k), alignment: .leading)
                .offset(x: 34 * k, y: level + (small ? 24 : 44) * k)
            }
        }
        .allowsHitTesting(false)
    }

    private func trail(_ r: Run, _ size: CGSize, _ p: inout Path) {
        let head = r.head * size.height, tail = min(r.tail * size.height, head - r.r * 0.5), n = 24
        func x(_ y: CGFloat) -> CGFloat { r.x * size.width + 3.2 * sin(y / 31 + r.x * 40) + 1.6 * sin(y / 13 + r.x * 9) } // it never runs quite straight
        var left: [CGPoint] = [], right: [CGPoint] = []
        for i in 0...n {
            let t = CGFloat(i) / CGFloat(n), y = tail + (head - tail) * t
            let near = max(0, 1 - (head - y) / (r.r * 3.2)) // 1 at the head
            let w = 0.9 + r.r * 0.14 + r.r * 0.72 * near * near * (3 - 2 * near)
            left.append(CGPoint(x: x(y) - w, y: y)); right.append(CGPoint(x: x(y) + w, y: y))
        }
        p.addLines(right + left.reversed()) // the same way round as the ellipses, or they would cut holes in it
        p.closeSubpath()
        p.addEllipse(in: CGRect(x: x(head) - r.r, y: head - r.r * 1.05, width: r.r * 2, height: r.r * 2.3))
        for (at, k) in [(CGFloat(0), CGFloat(0.34)), (0.31, 0.26), (0.58, 0.3)] where head - tail > r.r * 5 { // beads left along the way
            let y = tail + (head - tail) * at, b = r.r * k + 0.8
            p.addEllipse(in: CGRect(x: x(y) - b, y: y - b, width: b * 2, height: b * 2.5))
        }
    }
}

/// A stopped machine in the all-black window: its picture, dark, with the name over it. While its system is installed the dark part
/// grows from below like the liquid does.
struct BlackCover: View {
    let name: String
    let detail: String
    var level: Double? = nil
    var body: some View {
        GeometryReader { geo in
            let k = min(1, geo.size.width / 760)
            ZStack(alignment: .topLeading) {
                let top = level.map { geo.size.height * (0.68 - 0.58 * $0) }
                Color.black.opacity(top == nil ? 0.72 : 0.84).frame(height: geo.size.height - (top ?? 0)).offset(y: top ?? 0)
                VStack(alignment: .leading, spacing: (top == nil ? 10 : 4) * k) {
                    Text(name).font(.system(size: (top == nil ? 96 : 60) * k, weight: .bold)).tracking((top == nil ? -4.2 : -2.4) * k).lineLimit(1).minimumScaleFactor(0.35)
                    Text(detail).font(.system(size: max(13, 18 * k))).lineLimit(2).padding(.leading, 4)
                }
                .foregroundStyle(LeakColor.liquid)
                .frame(width: max(0, geo.size.width - 68 * k), alignment: .leading)
                .offset(x: 34 * k, y: top.map { $0 + 24 * k } ?? geo.size.height * 0.345 + 44 * k)
            }
        }
        .allowsHitTesting(false)
    }
}

/// The one filled button of the window.
struct LeakButtonStyle: ButtonStyle {
    @Environment(\.isEnabled) private var enabled
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 16, weight: .semibold))
            .foregroundStyle(LeakColor.buttonText)
            .padding(.horizontal, 26).padding(.vertical, 11)
            .background(Capsule().fill(LeakColor.button))
            .opacity(!enabled ? 0.4 : configuration.isPressed ? 0.75 : 1)
            .contentShape(Capsule())
    }
}

/// Words on the ground, underlined under the pointer.
struct LeakTextButtonStyle: ButtonStyle {
    @Environment(\.isEnabled) private var enabled
    @State private var over = false
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 15, weight: .medium))
            .foregroundStyle(LeakColor.text)
            .underline(over && enabled)
            .padding(.vertical, 8)
            .contentShape(Rectangle())
            .opacity(!enabled ? 0.45 : configuration.isPressed ? 0.6 : 1)
            .onHover { over = $0 }
    }
}
