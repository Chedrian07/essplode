#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
set -eu
cd "$(dirname "$0")/.."
source_fd=${1:-/opt/homebrew/share/qemu/edk2-x86_64-code.fd}
python3 tools/fw/logo.py --verify --source "$source_fd" --output "${2:-build/edk2-x86_64-code-cumpute.fd}"

# Exercise the traditional RAW path even on builds that ship LogoDxe with HII.
python3 -B - <<'PY'
from tools.fw import logo
from pathlib import Path
import struct

data = Path('tools/fw/logo.bmp').read_bytes()
art = logo.artwork(data)
width, height = struct.unpack_from('<ii', data, 18)
stride = (width * 3 + 3) & ~3
assert struct.unpack_from('<i', art[0], 22)[0] == abs(height)
rows = [data[i:i+stride] for i in range(54, len(data), stride)]
if height < 0:
    rows.reverse()
assert art[0][54:] == b''.join(rows)
assert art[1][5:-1] == b''.join(r[:width*3] for r in reversed(rows))

def fixture(size, erase):
    fv = bytearray(72)
    fv[16:32] = logo.UUID('8c8ce578-8a3d-4f1c-9935-896185c32dd3').bytes_le
    struct.pack_into('<Q4sIH', fv, 32, size, b'_FVH', 0x800 if erase else 0, 72)
    fv[55] = 2
    struct.pack_into('<II', fv, 56, 1, size)
    struct.pack_into('<H', fv, 50, -logo.checksum16(fv) & 65535)
    section = b'\x06\0\0\x19BM'
    f = bytearray(logo.BMP + bytes([0, 0, 2, 0x40, 30, 0, 0, 0]))
    f[16] = -sum(f) & 255
    f[17] = -sum(section) & 255
    f[23] = 7 ^ erase
    return (fv + f + section).ljust(size, bytes([erase]))

def reject(data, message):
    try:
        logo.Firmware(art).process(data)
    except ValueError as exc:
        assert message in str(exc), exc
    else:
        raise AssertionError('accepted ' + message)

for erase in (0, 255):
    result = logo.Firmware(art).process(fixture(0x90000, erase))
    assert result[100:100+len(data)] == art[0]
    logo.Firmware(art, verify=True).process(result)
    reject(fixture(4096, erase), 'does not fit')
    for index, error in [(50, 'FV header'), (88, 'FFS header'), (100, 'FFS data')]:
        bad = bytearray(result)
        bad[index] ^= 1
        reject(bad, error)
PY
