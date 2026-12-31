#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Replace the boot artwork in an unsigned OVMF code image, or verify it."""
import argparse
import lzma
from pathlib import Path
import struct
from tempfile import NamedTemporaryFile
from uuid import UUID

BMP = UUID('7bb28b99-61bb-11d5-9a5d-0090273fc14d').bytes_le
LOGO_DXE = UUID('f74d20ee-37e7-48fc-97f7-9b1047749c69').bytes_le
LZMA = UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf').bytes_le
SOURCE = Path('/opt/homebrew/share/qemu/edk2-x86_64-code.fd')
OUTPUT = Path('build/edk2-x86_64-code-cumpute.fd')


def require(ok, message):
    if not ok:
        raise ValueError(message)


def align(size, boundary):
    return (size + boundary - 1) & -boundary


def num(data, offset, size=4):
    require(0 <= offset <= len(data) - size, 'truncated field')
    return int.from_bytes(data[offset:offset+size], 'little')


def put(data, offset, value, size=4):
    require(0 <= offset <= len(data) - size, 'field out of bounds')
    data[offset:offset+size] = value.to_bytes(size, 'little')


def artwork(data):
    w, h, planes, depth, compression = struct.unpack_from('<iiHHI', data, 18)
    stride = align(w * 3, 4)
    require(data[:2] == b'BM' and num(data, 2) == len(data) and
            num(data, 10) == 54 and num(data, 14) == 40 and
            (planes, depth, compression) == (1, 24, 0) and
            0 < w <= 65535 and 0 < abs(h) <= 65535 and
            len(data) == 54 + abs(h) * stride, 'expected uncompressed 24-bit BMP')
    rows = [data[i:i+stride] for i in range(54, len(data), stride)]
    if h < 0:
        rows.reverse()
    header = bytearray(data[:54])
    put(header, 22, abs(h))
    bmp = bytes(header) + b''.join(rows)
    # HII image blocks use tightly packed BGR triples, first scanline first.
    pixels = b''.join(row[:3*w] for row in reversed(rows))
    return bmp, struct.pack('<BHH', 0x16, w, abs(h)) + pixels + b'\0'


def hii_logo(pe, image, verify):
    """Handle LogoDxe's single HII/EFI/BIN resource in a flat PE32+ image."""
    p = num(pe, 60)
    opt = p + 24
    require(pe[:2] == b'MZ' and pe[p:p+4] == b'PE\0\0' and
            num(pe, opt, 2) == 0x20b and num(pe, p+20, 2) == 240 and
            num(pe, opt+32) == num(pe, opt+36) == 4096 and
            num(pe, opt+56) == len(pe) and num(pe, opt+64) == 0 and
            not num(pe, opt+144, 8), 'unsupported or signed LogoDxe PE')
    # Only .reloc follows .rsrc. Its contents refer to earlier, unmoved data.
    reloc = opt + 240 + 40 * (num(pe, p+6, 2) - 1)
    resource = reloc - 40
    start, old_end = num(pe, resource+12), num(pe, reloc+12)
    for section, name, pos, end, directory in (
            (resource, b'.rsrc', start, old_end, opt+128),
            (reloc, b'.reloc', old_end, len(pe), opt+152)):
        require(pe[section:section+8].rstrip(b'\0') == name and
                struct.unpack_from('<4I', pe, section+8) == (end-pos, pos, end-pos, pos)
                and struct.unpack_from('<II', pe, directory) == (pos, end-pos),
                'unexpected PE section layout')
    r = pe[start:old_end]
    entry = 0
    for level, name in enumerate(('HII', 'EFI', 'BIN')):
        require(num(r, entry+12) == 1, 'expected one named resource')
        label, child = struct.unpack_from('<II', r, entry+16)
        require(label >> 31 and child >> 31 == (level < 2), 'bad resource directory')
        label &= 0x7fffffff
        require(r[label:label+8] == b'\x03\0' + name.encode('utf-16le'), 'wrong resource')
        entry = child & 0x7fffffff
    base = num(r, entry) - start
    size = num(r, entry+4)
    pkg = base + 20
    block = pkg + 12
    require(base >= entry+16 and base+size <= len(r) and
            r[base:base+16] == LOGO_DXE and num(r, base+16) == size and
            num(r, pkg, 3) == size-24 and r[pkg+3] == 6 and num(r, pkg+4) == 12 and
            r[base+size-4:base+size] == b'\x04\0\0\xdf' and
            not any(r[base+size:]), 'unexpected HII package list')
    end = pkg + num(r, pkg+8)
    if verify:
        require(end == pkg and r[block:base+size-4] == image, 'HII logo mismatch')
        return pe
    # The original indexed image has a palette after the END block.
    if end == pkg:
        end = base+size-4
    kind = r[block]
    count = num(r, block+1+(kind == 0x14), 2) * num(r, block+3+(kind == 0x14), 2)
    require(kind in (0x14, 0x16) and end <= base+size-4 and r[end-1] == 0 and
            end-block == (7+count if kind == 0x14 else 6+3*count),
            'expected a single HII logo image')
    require(12+len(image) < 1 << 24, 'image too large for HII package')
    package = struct.pack('<III', (6 << 24) | (12+len(image)), 12, 0) + image
    size = 24 + len(package)
    result = bytearray(pe[:start+base])
    put(result, start+entry+4, size)
    result.extend(LOGO_DXE + struct.pack('<I', size) + package + b'\x04\0\0\xdf')
    result.extend(bytes(-len(result) % 4096))
    delta = len(result) - old_end
    for field in (opt+8, opt+56, opt+132, opt+152, resource+8, resource+16,
                  reloc+12, reloc+20):
        put(result, field, num(pe, field) + delta)
    result.extend(pe[old_end:])
    return bytes(result)


def checksum16(header):
    return sum(v for v, in struct.iter_unpack('<H', header)) & 0xffff


class Firmware:
    def __init__(self, art, verify=False):
        self.bmp, self.image = art
        self.verify = verify
        self.logos = 0
        self.files = 0

    def sections(self, data, guid):
        out = bytearray()
        pos = 0
        while pos < len(data):
            size = num(data, pos, 3)
            kind = num(data, pos+3, 1)
            head = 4
            if size == 0xffffff:
                size = num(data, pos+4)
                head = 8
            require(head <= size <= len(data)-pos, 'invalid section size')
            body = data[pos+head:pos+size]
            if kind == 0x17:
                body = self.volume(body)
            elif kind == 2 and body[:16] == LZMA:
                offset = num(body, 16, 2) - head
                require(20 <= offset <= len(body)-13, 'invalid LZMA offset')
                stream = body[offset:]
                expected = num(stream, 5, 8)
                require(expected <= 128 << 20, 'oversized LZMA payload')
                decoder = lzma.LZMADecompressor(lzma.FORMAT_ALONE, memlimit=128 << 20)
                plain = decoder.decompress(stream, max_length=expected+1)
                require(decoder.eof and not decoder.unused_data and len(plain) == expected,
                        'invalid LZMA stream length')
                changed = self.sections(plain, None)
                if changed != plain:
                    filters = [dict(id=lzma.FILTER_LZMA1, dict_size=1 << 22, lc=3, lp=0, pb=2)]
                    encoded = lzma.compress(changed, format=lzma.FORMAT_ALONE, filters=filters)
                    body = body[:offset] + encoded[:5] + struct.pack('<Q', len(changed)) + encoded[13:]
                    print('LZMA bytes', len(stream), '->', len(body)-offset)
            elif kind == 0x19 and guid == BMP:
                self.logos += 1
                require(body == self.bmp if self.verify else body.startswith(b'BM'), 'BMP mismatch')
                body = self.bmp
            elif kind == 0x10 and guid == LOGO_DXE:
                self.logos += 1
                body = hii_logo(body, self.image, self.verify)
            if head == 4 and len(body)+4 >= 0xffffff:
                head = 8
                if kind == 2:
                    body = bytearray(body)
                    put(body, 16, num(body, 16, 2)+4, 2)
            total = len(body)+head
            out.extend((total if head == 4 else 0xffffff).to_bytes(3, 'little'))
            out.append(kind)
            if head == 8:
                out.extend(struct.pack('<I', total))
            out.extend(body)
            pos += size
            if pos < len(data):
                padding = min(-pos % 4, len(data)-pos)
                require(not any(data[pos:pos+padding]), 'bad section padding')
                pos += padding
                out.extend(bytes(-len(out) % 4))
        return bytes(out)

    def volume(self, data):
        length = len(data)
        h = num(data, 48, 2)
        require(data[40:44] == b'_FVH' and num(data, 32, 8) == length and
                64 <= h <= length and not h % 2 and not checksum16(data[:h]),
                'invalid FV header or checksum')
        erase = b'\xff' if num(data, 44) & 0x800 else b'\0'
        pos = align(h, 8)
        out = bytearray(data[:pos])
        while pos < length and data[pos:pos+24] != erase*24:
            head = 32 if num(data, pos+19, 1) & 1 else 24
            header = bytearray(data[pos:pos+head])
            size = num(header, 24, 8) if head == 32 else num(header, 20, 3)
            require(head <= size <= length-pos, 'invalid FFS size')
            self.files += 1
            body = data[pos+head:pos+size]
            attr = header[19]
            require((sum(header)-header[17]-header[23]) % 256 == 0, 'FFS header checksum')
            require(header[17] == (-sum(body) % 256 if attr & 0x40 else 0xaa),
                    'FFS data checksum')
            if len(out) != pos:
                require(not attr & 0x3e and header[18] != 0xf0, 'cannot move fixed/aligned FFS')
            if header[18] not in (1, 0xf0):
                body = self.sections(body, header[:16])
            if len(body)+head >= 0xffffff and head == 24:
                require(data[16:32] == UUID('5473c07a-3dcb-4dca-bd6f-1e9689e7349a').bytes_le,
                        'large FFS requires FFS3')
                header[19] |= 1
                header.extend(bytes(8))
                head = 32
            if head == 32:
                put(header, 20, 0, 3)
                put(header, 24, head+len(body), 8)
            else:
                put(header, 20, head+len(body), 3)
            header[16] = header[17] = 0
            header[16] = (header[23]-sum(header)) % 256
            header[17] = -sum(body) % 256 if attr & 0x40 else 0xaa
            if size != head+len(body):
                print('FFS', UUID(bytes_le=bytes(header[:16])), size, '->', head+len(body))
            out.extend(header)
            out.extend(body)
            out.extend(erase * (-len(out) % 8))
            pos = align(pos+size, 8)
        require(data[pos:] == erase*(length-pos), 'unexpected bytes in FV free space')
        require(len(out) <= length, 'replacement does not fit in FV')
        out.extend(erase*(length-len(out)))
        put(out, 50, 0, 2)
        put(out, 50, -checksum16(out[:h]) % 65536, 2)
        return bytes(out)

    def process(self, data):
        out = bytearray()
        while len(out) < len(data):
            pos = len(out)
            size = num(data, pos+32, 8)
            require(0 < size <= len(data)-pos, 'invalid FV length')
            out.extend(self.volume(data[pos:pos+size]))
        require(self.logos == 1, f'expected one logo, found {self.logos}')
        if self.verify:
            require(out == data, 'noncanonical padding or headers')
            print(f'Verified logo and checksums in {self.files} FFS files, {len(data)} bytes')
        return bytes(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--verify', action='store_true')
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--logo', type=Path, default=Path(__file__).with_name('logo.bmp'))
    parser.add_argument('--output', type=Path, default=OUTPUT)
    args = parser.parse_args()
    try:
        art = artwork(args.logo.read_bytes())
        if args.verify:
            result = args.output.read_bytes()
        else:
            require(args.output.resolve() != args.source.resolve(), 'refusing to overwrite source')
            result = Firmware(art).process(args.source.read_bytes())
        require(len(result) == args.source.stat().st_size, 'firmware length changed')
        Firmware(art, verify=True).process(result)
        if not args.verify:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            # Publish only a complete image, even if an app build runs concurrently.
            with NamedTemporaryFile(dir=args.output.parent, delete=False) as tmp:
                path = Path(tmp.name)
                try:
                    tmp.write(result)
                    tmp.close()
                    path.chmod(0o644)
                    path.replace(args.output)
                finally:
                    path.unlink(missing_ok=True)
    except (ValueError, OSError, struct.error, OverflowError, lzma.LZMAError) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
