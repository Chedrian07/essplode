// SPDX-License-Identifier: GPL-3.0-only
import Foundation

/// One Windows image on an installer disc.
struct WindowsEdition: Equatable {
    static let pro = "Professional", home = "Core" // Microsoft's own ids: the same in every language
    let index: Int
    let id: String

    /// The editions Essplode installs, with the key that only tells setup which edition it is. It does not activate Windows.
    static let setupKeys = [pro: "VK7JG-NPHTM-C97JM-9MPGT-3V66T", home: "YTMG3-N6DKC-DKB77-7M9GH-8HVX7"]
    static func title(_ id: String) -> String { id == home ? "Home" : "Pro" }
}

/// Reads which editions a Windows installer disc holds. The list is XML in sources/install.wim (or .esd), and Windows discs
/// keep their files in a UDF file system, so this reads just enough of UDF to find that file. Nothing is mounted.
enum WindowsDisc {
    /// Empty when the disc cannot be read this way.
    static func editions(_ url: URL) -> [WindowsEdition] {
        guard let disc = UDF(url), let sources = disc.find("sources", in: disc.root) else { return [] }
        for name in ["install.wim", "install.esd"] {
            if let file = disc.find(name, in: sources), let xml = imageList(disc, file) { return parse(xml) }
        }
        return []
    }

    /// Whether the firmware finds something to start on the disc. Discs list what starts a PC in a boot catalog (El Torito), and
    /// a UEFI entry there points to a small FAT image. The first 64-bit Vista has none, and copying tools often drop it.
    static func startsOnUEFI(_ url: URL) -> Bool {
        let fd = open(url.path, O_RDONLY | O_CLOEXEC)
        guard fd >= 0 else { return false }
        defer { close(fd) }
        func block(_ at: Int) -> [UInt8]? {
            var b = [UInt8](repeating: 0, count: 2048)
            return b.withUnsafeMutableBytes { pread(fd, $0.baseAddress, 2048, off_t(at) * 2048) } == 2048 ? b : nil
        }
        for at in 16..<32 {
            guard let d = block(at), d[1..<6].elementsEqual("CD001".utf8), d[0] != 255 else { break }
            guard d[0] == 0, d[7..<30].elementsEqual("EL TORITO SPECIFICATION".utf8), let catalog = block(UDF.le(d, 71, 4)) else { continue }
            var platform = catalog[1]
            for i in stride(from: 32, to: 2048, by: 32) {
                if catalog[i] == 0x90 || catalog[i] == 0x91 { platform = catalog[i + 1] }
                guard catalog[i] == 0x88, let image = block(UDF.le(catalog, i + 8, 4)) else { continue }
                // The firmware tries every entry, whatever platform it names, so a FAT image counts too (FAT12 and 16, or FAT32).
                if platform == 0xef || [54, 82].contains(where: { image[$0..<$0 + 3].elementsEqual("FAT".utf8) }) { return true }
            }
        }
        // Without an entry, the firmware can still find this file in a UDF file system. When in doubt, the disc is let through.
        guard let disc = UDF(url), let efi = disc.find("efi", in: disc.root), let boot = disc.find("boot", in: efi) else { return false }
        return disc.find("bootx64.efi", in: boot) != nil
    }

    /// The WIM header says where its XML is: 7 bytes of size, one of flags, 8 of offset, from byte 72.
    private static func imageList(_ disc: UDF, _ file: UDF.File) -> Data? {
        guard let head = disc.read(file, at: 0, count: 96), head.starts(with: Array("MSWIM\0\0\0".utf8)) else { return nil }
        let size = UDF.le(head, 72, 7), offset = UDF.le(head, 80, 8)
        guard size > 0, size <= 4 << 20, offset > 0, let xml = disc.read(file, at: offset, count: size) else { return nil }
        return Data(xml)
    }

    static func parse(_ xml: Data) -> [WindowsEdition] {
        // Always little-endian, usually with the two-byte mark in front. A disc must not be able to make the app open other files or addresses.
        let body = xml.starts(with: [0xff, 0xfe]) ? xml.dropFirst(2) : xml
        guard let text = String(data: body, encoding: .utf16LittleEndian), let doc = try? XMLDocument(xmlString: text, options: .nodeLoadExternalEntitiesNever),
              let images = try? doc.nodes(forXPath: "/WIM/IMAGE") else { return [] }
        return images.compactMap { node in
            guard let image = node as? XMLElement, let index = image.attribute(forName: "INDEX")?.stringValue.flatMap({ Int($0) }),
                  let id = (try? image.nodes(forXPath: "WINDOWS/EDITIONID"))?.first?.stringValue else { return nil }
            return WindowsEdition(index: index, id: id)
        }
    }
}

/// Read-only UDF, as far as installer discs use it: 2048-byte blocks and one plain partition.
private final class UDF {
    struct File { var size: Int; var extents: [(at: Int, length: Int)]; var inline: [UInt8]? }
    private let fd: Int32
    private var partition = 0
    private(set) var root = File(size: 0, extents: [], inline: nil)

    static func le(_ b: [UInt8], _ at: Int, _ n: Int) -> Int {
        guard at >= 0, at + n <= b.count else { return 0 }
        let v = (0..<n).reduce(UInt64(0)) { $0 | UInt64(b[at + $1]) << (8 * UInt64($1)) }
        return Int(exactly: v) ?? 0
    }

    init?(_ url: URL) {
        fd = open(url.path, O_RDONLY | O_CLOEXEC)
        guard fd >= 0, let anchor = raw(256 * 2048, 2048), Self.le(anchor, 0, 2) == 2 else { return nil }
        var fileSet: Int?
        let first = Self.le(anchor, 20, 4), count = min(Self.le(anchor, 16, 4) / 2048, 64)
        for i in 0..<count {
            guard let d = raw((first + i) * 2048, 2048) else { return nil }
            let tag = Self.le(d, 0, 2)
            if tag == 8 { break }
            if tag == 5 { partition = Self.le(d, 188, 4) }
            if tag == 6 {
                guard Self.le(d, 212, 4) == 2048, Self.le(d, 268, 4) == 1, d[440] == 1 else { return nil }
                fileSet = Self.le(d, 252, 4)
            }
        }
        guard partition > 0, let fileSet, let set = raw((partition + fileSet) * 2048, 2048), Self.le(set, 0, 2) == 256,
              let top = file(block: Self.le(set, 404, 4)) else { return nil }
        root = top
    }
    deinit { if fd >= 0 { close(fd) } }

    private func raw(_ at: Int, _ count: Int) -> [UInt8]? {
        var b = [UInt8](repeating: 0, count: count)
        return b.withUnsafeMutableBytes { pread(fd, $0.baseAddress, count, off_t(at)) } == count ? b : nil
    }

    /// A file entry (tag 261, or 266 for the longer form) and where its contents are.
    private func file(block: Int) -> File? {
        guard let e = raw((partition + block) * 2048, 2048) else { return nil }
        let tag = Self.le(e, 0, 2)
        guard tag == 261 || tag == 266 else { return nil }
        let base = tag == 261 ? 168 : 208
        let start = base + 8 + Self.le(e, base, 4), length = Self.le(e, base + 4, 4), kind = e[34] & 7
        guard start + length <= e.count else { return nil }
        var f = File(size: Self.le(e, 56, 8), extents: [], inline: nil)
        if kind == 3 { f.inline = Array(e[start..<start + length]); return f }
        guard kind <= 1 else { return nil }
        let step = kind == 0 ? 8 : 16
        for at in stride(from: start, to: start + length - step + 1, by: step) {
            let n = Self.le(e, at, 4)
            if n == 0 { break }
            guard n >> 30 == 0 else { return nil } // holes, or a list that goes on in another block
            f.extents.append(((partition + Self.le(e, at + 4, 4)) * 2048, n))
        }
        return f
    }

    func read(_ f: File, at offset: Int, count: Int) -> [UInt8]? {
        guard offset >= 0, count >= 0, count <= f.size, offset <= f.size - count else { return nil }
        if let b = f.inline { return offset + count <= b.count ? Array(b[offset..<offset + count]) : nil }
        var out: [UInt8] = [], skip = offset
        for x in f.extents where out.count < count {
            if skip >= x.length { skip -= x.length; continue }
            guard let part = raw(x.at + skip, min(x.length - skip, count - out.count)) else { return nil }
            out += part; skip = 0
        }
        return out.count == count ? out : nil
    }

    func find(_ name: String, in dir: File) -> File? {
        guard dir.size <= 1 << 20, let d = read(dir, at: 0, count: dir.size) else { return nil }
        var i = 0
        while i + 38 <= d.count, Self.le(d, i, 2) == 257 {
            let n = Int(d[i + 19]), start = i + 38 + Self.le(d, i + 36, 2)
            guard start + n <= d.count else { return nil }
            if d[i + 18] & 0x0c == 0, n > 1 { // neither deleted nor the parent folder; the first byte tells 8 or 16 bits a letter
                let text = d[start + 1..<start + n]
                let found = d[start] == 16 ? String(bytes: text, encoding: .utf16BigEndian) : String(bytes: text, encoding: .isoLatin1)
                if found?.lowercased() == name { return file(block: Self.le(d, i + 24, 4)) }
            }
            i = (start + n + 3) & ~3
        }
        return nil
    }
}
