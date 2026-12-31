// SPDX-License-Identifier: GPL-3.0-only
import AppKit
import SwiftUI

/// The screen of a machine whose own window has not opened yet, as it is now. The machine shares it in memory named after its process
/// (src/live.h, same layout), and only while somebody keeps asking for it.
final class LiveScreen {
    private static let pixels = 16384, magic: UInt32 = 0x314d5543, most = (w: 4096, h: 2304)
    private static var size: Int { pixels + most.w * most.h * 4 }
    private static func name(_ pid: Int32) -> String { "/cumpute.\(pid)" }

    private let base: UnsafeMutableRawPointer
    private var seen: UInt32 = 0
    private var surfaces: [IOSurface] = [], next = 0

    private static func open(_ pid: Int32) -> Int32? { // shm_open has a variable number of arguments, which Swift does not import
        typealias Open = @convention(c) (UnsafePointer<CChar>, Int32) -> Int32 // without O_CREAT there are only two
        guard pid > 1, let f = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "shm_open") else { return nil }
        let fd = unsafeBitCast(f, to: Open.self)(name(pid), O_RDWR)
        var st = stat()
        guard fd >= 0 else { return nil }
        guard fstat(fd, &st) == 0, st.st_uid == getuid(), Int(st.st_size) >= size else { close(fd); return nil }
        return fd
    }

    /// Whether this machine's window is still inside: the memory is there exactly as long.
    static func isInside(_ pid: Int32) -> Bool {
        guard let fd = open(pid) else { return false }
        close(fd)
        return true
    }

    /// A machine that was killed leaves its memory behind.
    static func forget(_ pid: Int32) { shm_unlink(name(pid)) }

    init?(pid: Int32) {
        guard let fd = Self.open(pid) else { return nil }
        defer { close(fd) }
        guard let p = mmap(nil, Self.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), p != MAP_FAILED else { return nil }
        base = p
        guard p.load(as: UInt32.self) == Self.magic else { return nil } // deinit unmaps it
    }

    deinit { munmap(base, Self.size) }

    private func word(_ at: Int) -> UInt32 { OSMemoryBarrier(); defer { OSMemoryBarrier() }; return base.load(fromByteOffset: at, as: UInt32.self) }

    /// Asks for more pictures, for a second, and returns the newest one if it is new and whole.
    func newest() -> IOSurface? {
        base.storeBytes(of: clock_gettime_nsec_np(CLOCK_UPTIME_RAW), toByteOffset: 16, as: UInt64.self)
        let seq = word(12), w = Int(word(4)), h = Int(word(8))
        guard seq != 0, seq & 1 == 0, seq != seen, w > 0, h > 0, w <= Self.most.w, h <= Self.most.h, let s = surface(w, h) else { return nil }
        s.lock(options: [], seed: nil)
        for y in 0..<h { memcpy(s.baseAddress + y * s.bytesPerRow, base + Self.pixels + y * w * 4, w * 4) }
        s.unlock(options: [], seed: nil)
        guard word(12) == seq else { return nil } // written meanwhile: the next look gets it
        seen = seq
        return s
    }

    private func surface(_ w: Int, _ h: Int) -> IOSurface? { // one that is not on the screen
        if surfaces.first?.width != w || surfaces.first?.height != h {
            surfaces = (0..<3).compactMap { _ in
                IOSurface(properties: [.width: w, .height: h, .bytesPerElement: 4, .pixelFormat: 0x42475241 as UInt32]) // BGRA
            }
            for s in surfaces {
                if let space = CGColorSpace(name: CGColorSpace.sRGB)?.copyPropertyList() { IOSurfaceSetValue(s, "IOSurfaceColorSpace" as CFString, space) }
            }
        }
        guard !surfaces.isEmpty else { return nil }
        next = (next + 1) % surfaces.count
        return surfaces[next]
    }
}

/// Shows a LiveScreen over the machine's last picture. It sees no clicks: the picture's button gets them.
struct LiveScreenView: NSViewRepresentable {
    let pid: Int32
    var paused = false // out of sight: the last picture stays and the machine is not asked for more
    func makeNSView(context: Context) -> LiveNSView { let v = LiveNSView(pid: pid); v.paused = paused; return v }
    func updateNSView(_ v: LiveNSView, context: Context) { v.paused = paused; v.follow(pid); v.draw() }

    final class LiveNSView: NSView {
        private var pid: Int32, screen: LiveScreen?, link: CADisplayLink?
        var paused = false

        init(pid: Int32) {
            self.pid = pid
            screen = LiveScreen(pid: pid)
            super.init(frame: .zero)
            wantsLayer = true
            layerContentsRedrawPolicy = .never
            layer?.contentsGravity = .resizeAspect // all of it: setup's text goes right to the edges
            layer?.masksToBounds = true
            setAccessibilityElement(false)
        }

        required init?(coder: NSCoder) { nil }

        func follow(_ new: Int32) {
            guard new != pid else { return }
            pid = new
            screen = LiveScreen(pid: new)
            layer?.contents = nil
            layer?.backgroundColor = nil
        }

        override func hitTest(_ point: NSPoint) -> NSView? { nil }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            link?.invalidate()
            link = nil
            guard window != nil else { return }
            let l = displayLink(target: self, selector: #selector(look))
            l.preferredFrameRateRange = CAFrameRateRange(minimum: 24, maximum: 30, preferred: 30)
            l.add(to: .main, forMode: .common)
            link = l
        }

        @objc func look() { if let window, window.occlusionState.contains(.visible) { draw() } }

        func draw() {
            guard !paused else { return }
            if screen == nil { screen = LiveScreen(pid: pid) } // not ready at the first look
            guard let s = screen?.newest() else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer?.contents = s
            layer?.backgroundColor = .black // beside it, over the older picture
            CATransaction.commit()
        }
    }
}
