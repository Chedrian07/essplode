// SPDX-License-Identifier: GPL-3.0-only
import Foundation

/// Prepares a new, empty disk image for Haiku. Haiku's Installer copies the system but makes no EFI partition, and formatting
/// the whole disk gives one that the firmware cannot start. So the disk gets a GPT with the EFI partition of the user's own
/// Haiku disc, copied as it is, and an empty BFS volume named Haiku, which is then the only disk the Installer offers.
enum HaikuDisk {
    static let sector: UInt64 = 512
    static let alignment: UInt64 = 2048 // sectors, 1 MB
    static let espSectors: UInt64 = 32 * 2048 // at least; more when the disc's own is larger
    static let sizes: ClosedRange<UInt64> = 4 << 30 ... 1 << 40 // Haiku lays larger volumes out differently

    /// The EFI partition of a Haiku "anyboot" disc, which has an MBR beside its ISO 9660 file system.
    static func efiPartition(ofDisc url: URL) throws -> Data {
        let missing = EssplodeError.message("This Haiku disc has no EFI partition, so Haiku could not start from the disk. Use a 64-bit anyboot ISO from haiku-os.org.")
        let f = try FileHandle(forReadingFrom: url)
        defer { try? f.close() }
        guard let mbr = try f.read(upToCount: 512), mbr.count == 512 else { throw missing }
        let b = [UInt8](mbr)
        guard b[510] == 0x55, b[511] == 0xaa else { throw missing }
        for i in 0..<4 {
            let e = 446 + 16 * i
            func le32(_ at: Int) -> UInt64 { (0..<4).reduce(0) { $0 | UInt64(b[at + $1]) << (8 * UInt64($1)) } }
            let start = le32(e + 8), count = le32(e + 12)
            guard b[e + 4] == 0xef, start > 0, count > 0, count <= 512 * 2048 else { continue }
            try f.seek(toOffset: start * sector)
            guard let data = try f.read(upToCount: Int(count * sector)), data.count == Int(count * sector) else { throw missing }
            guard data[510] == 0x55, data[511] == 0xaa else { throw missing } // a FAT boot sector
            return data
        }
        throw missing
    }

    /// Writes the partitions to an all-zero image.
    static func prepare(_ url: URL, efi: Data, now: Date = Date()) throws {
        let f = try FileHandle(forUpdating: url)
        defer { try? f.close() }
        let size = try f.seekToEnd()
        guard sizes.contains(size), size % sector == 0 else { throw EssplodeError.message("Haiku needs a disk of 4 GB to 1 TB, in whole sectors of 512 bytes.") }
        let sectors = size / sector
        func put(_ data: Data, _ at: UInt64) throws { try f.seek(toOffset: at); try f.write(contentsOf: data) }

        let efiSectors = (max(espSectors, UInt64(efi.count) / sector) + alignment - 1) / alignment * alignment
        let first = alignment + efiSectors
        let last = (sectors - 34) / alignment * alignment - 1
        try put(efi, alignment * sector)
        for (offset, data) in bfs(bytes: (last - first + 1) * sector, now: now) { try put(data, first * sector + offset) }

        var table = Data()
        table.append(entry("C12A7328-F81F-11D2-BA4B-00A0C93EC93B", alignment, first - 1, "EFI"))
        table.append(entry("42465331-3BA3-10F1-802A-4861696B7521", first, last, "Haiku")) // Haiku's own type for BFS
        table.append(Data(count: 128 * 128 - table.count))
        let disk = UUID()
        func header(at me: UInt64, other: UInt64, table at: UInt64) -> Data {
            var h = Data("EFI PART".utf8)
            h.le(UInt32(0x10000)); h.le(UInt32(92)); h.le(UInt32(0)); h.le(UInt32(0))
            h.le(me); h.le(other); h.le(UInt64(34)); h.le(sectors - 34)
            h.append(guid(disk)); h.le(at); h.le(UInt32(128)); h.le(UInt32(128)); h.le(crc32(table))
            var crc = Data()
            crc.le(crc32(h))
            h.replaceSubrange(16..<20, with: crc)
            return h
        }
        var mbr = Data(count: 446)
        mbr.append(contentsOf: [0, 0, 2, 0, 0xee, 0xff, 0xff, 0xff])
        mbr.le(UInt32(1)); mbr.le(UInt32(min(sectors - 1, 0xffff_ffff)))
        mbr.append(Data(count: 48))
        mbr.append(contentsOf: [0x55, 0xaa])
        try put(table, (sectors - 33) * sector)
        try put(header(at: sectors - 1, other: 1, table: sectors - 33), (sectors - 1) * sector)
        try put(table, 2 * sector)
        try put(header(at: 1, other: sectors - 1, table: 2), sector)
        try put(mbr, 0)
    }

    /// An empty BFS volume as (offset, bytes) pieces; everything else in it is zero. The layout is the one Haiku's own
    /// `mkfs -t bfs` gives for volumes over 1 GB: 2 KB blocks in groups of 65536, the superblock, the block bitmap, a log of
    /// 4096 blocks, the indices, and the root directory at the start of group 8. The Installer refuses a volume without
    /// indices.
    static func bfs(bytes: UInt64, now: Date) -> [(UInt64, Data)] {
        let block: UInt64 = 2048, group: UInt64 = 65536, logSize: UInt64 = 4096
        let blocks = bytes / block, blocksPerMap = block * 8
        let log = 1 + (blocks + blocksPerMap - 1) / blocksPerMap // behind the superblock and the bitmap
        let indices = log + logSize, root = 8 * group
        let time = UInt64(max(0, now.timeIntervalSince1970)) << 16
        var pieces: [(UInt64, Data)] = []

        func run(_ d: inout Data, _ start: UInt64, _ count: UInt64) {
            d.le(UInt32(start / group)); d.le(UInt16(start % group)); d.le(UInt16(count))
        }
        /// A directory or index: its inode, then a B+tree of names and block numbers in the blocks after it.
        func directory(at: UInt64, parent: UInt64, mode: UInt32, type: UInt32 = 0, treeBlocks: UInt64, keyType: UInt32 = 0,
                       entries: [(String, UInt64)] = [], attribute: Data = Data()) {
            var d = Data()
            d.le(UInt32(0x3bbe_0ad9))
            run(&d, at, 1)
            d.le(UInt32(0)); d.le(UInt32(0)) // owner and group
            d.le(mode); d.le(UInt32(0x0004_0001)) // in use
            d.le(time); d.le(time)
            run(&d, parent, 1)
            run(&d, 0, 0)
            d.le(type); d.le(UInt32(block)); d.le(UInt32(0))
            run(&d, at + 1, treeBlocks)
            d.append(Data(count: 11 * 8))
            d.le(treeBlocks * block) // the bytes those blocks hold
            d.append(Data(count: 32))
            d.le(block) // the bytes in use
            d.le(time); d.le(UInt64(0))
            d.append(attribute)
            pieces.append((at * block, d))

            let node: UInt64 = 1024, none = UInt64.max
            var t = Data()
            t.le(UInt32(0x69f6_c2e8)); t.le(UInt32(node)); t.le(UInt32(1)); t.le(keyType) // one level
            t.le(node); t.le(none); t.le(block)
            t.append(Data(count: Int(node) - t.count))
            t.le(none); t.le(none); t.le(none)
            let keys = entries.map { Data($0.0.utf8) }
            t.le(UInt16(keys.count)); t.le(UInt16(keys.reduce(0) { $0 + $1.count }))
            for k in keys { t.append(k) }
            t.append(Data(count: (8 - t.count % 8) % 8))
            var end = 0
            for k in keys { end += k.count; t.le(UInt16(end)) } // where each key ends
            for e in entries { t.le(e.1) }
            pieces.append(((at + 1) * block, t))
        }

        // The indices every BFS volume has, in the order Haiku makes them. A tree in the indices' directory is sorted by name.
        let string: (UInt32, UInt32, UInt32) = (0x2100_4000, 0x4353_5452, 0) // mode, CSTR, the tree's kind of key
        let number: (UInt32, UInt32, UInt32) = (0x2020_4000, 0x4c4c_4e47, 3) // LLNG
        var next = indices + 3, found: [(String, UInt64)] = []
        for (name, kind) in [("name", string), ("BEOS:APP_SIG", string), ("last_modified", number), ("size", number)] {
            directory(at: next, parent: indices, mode: kind.0, type: kind.1, treeBlocks: 32, keyType: kind.2)
            found.append((name, next))
            next += 33
        }
        directory(at: indices, parent: indices, mode: 0x2100_41c0, treeBlocks: 2,
                  entries: found.sorted { $0.0.utf8.lexicographicallyPrecedes($1.0.utf8) })

        var id = Data()
        id.le(UInt32(0x554c_4c47)); id.le(UInt16(12)); id.le(UInt16(8)) // be:volume_id, a random number
        id.append(contentsOf: "be:volume_id".utf8)
        id.append(Data(count: 3))
        id.le(UInt64.random(in: 1...UInt64.max))
        directory(at: root, parent: root, mode: 0x0100_41ed, treeBlocks: 2, entries: [(".", root), ("..", root)], attribute: id) // rwxr-xr-x

        var map = Data(repeating: 0xff, count: Int(next / 8))
        if next % 8 != 0 { map.append(UInt8((1 << (next % 8)) - 1)) }
        pieces.append((block, map))
        pieces.append((block * (1 + root / blocksPerMap), Data([7])))

        var sb = Data("Haiku".utf8)
        sb.append(Data(count: 32 - sb.count))
        sb.le(UInt32(0x4246_5331)); sb.le(UInt32(0x4249_4745)) // BFS1, BIGE
        sb.le(UInt32(block)); sb.le(UInt32(11))
        sb.le(blocks); sb.le(next + 3)
        sb.le(UInt32(block)) // an inode is one block
        sb.le(UInt32(0xdd12_1031))
        sb.le(UInt32(group / blocksPerMap)); sb.le(UInt32(16)); sb.le(UInt32((blocks + group - 1) / group))
        sb.le(UInt32(0x434c_454e)) // CLEN
        run(&sb, log, logSize)
        sb.le(UInt64(0)); sb.le(UInt64(0)) // the log is empty
        sb.le(UInt32(0x15b6_830e))
        run(&sb, root, 1)
        run(&sb, indices, 1)
        pieces.append((512, sb))
        return pieces
    }

    private static func entry(_ type: String, _ first: UInt64, _ last: UInt64, _ name: String) -> Data {
        var d = guid(UUID(uuidString: type)!)
        d.append(guid(UUID()))
        d.le(first); d.le(last); d.le(UInt64(0))
        for c in name.utf16 { d.le(c) }
        d.append(Data(count: 128 - d.count))
        return d
    }

    /// The first three fields of a GUID are little-endian on disk.
    private static func guid(_ u: UUID) -> Data {
        let b = withUnsafeBytes(of: u.uuid) { [UInt8]($0) }
        return Data([3, 2, 1, 0, 5, 4, 7, 6].map { b[$0] } + b[8...])
    }

    private static func crc32(_ data: Data) -> UInt32 {
        var c: UInt32 = 0xffff_ffff
        for byte in data {
            c ^= UInt32(byte)
            for _ in 0..<8 { c = c & 1 != 0 ? c >> 1 ^ 0xedb8_8320 : c >> 1 }
        }
        return ~c
    }
}

private extension Data {
    mutating func le<T: FixedWidthInteger>(_ v: T) { Swift.withUnsafeBytes(of: v.littleEndian) { append(contentsOf: $0) } }
}
