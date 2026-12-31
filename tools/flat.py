# SPDX-License-Identifier: GPL-3.0-only
"""flat.py image.x86 out.bin: the memory image of a static Mach-O, from 0x100000 up; its entry point in out.bin.entry.
flat.py -r rom.o out.rom: the .text of the ELF object, as a ROM."""
import struct, sys
if sys.argv[1] == '-r':
    b = open(sys.argv[2], 'rb').read()
    shoff, = struct.unpack_from('<Q', b, 0x28)
    n, names = struct.unpack_from('<HH', b, 0x3c)
    sh = [struct.unpack_from('<IIQQQQIIQQ', b, shoff + 64 * i) for i in range(n)]
    for s in sh:
        if b[sh[names][4] + s[0]:].startswith(b'.text\0'):
            open(sys.argv[3], 'wb').write(b[s[4]:s[4] + s[5]])
else:
    b = open(sys.argv[1], 'rb').read()
    off, mem, entry = 32, bytearray(), 0
    for _ in range(struct.unpack_from('<I', b, 16)[0]):
        cmd, size = struct.unpack_from('<II', b, off)
        if cmd == 0x19:
            va, vs, fo, fs = struct.unpack_from('<QQQQ', b, off + 24)
            at = va - 0x100000
            mem.extend(bytes(max(0, at + fs - len(mem))))
            mem[at:at + fs] = b[fo:fo + fs]
        elif cmd == 5:
            entry, = struct.unpack_from('<Q', b, off + 16 + 16 * 8)
        off += size
    open(sys.argv[2] + '.entry', 'w').write(hex(entry))
    open(sys.argv[2], 'wb').write(mem)
