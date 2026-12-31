# SPDX-License-Identifier: GPL-3.0-only
# RAW FOLDER: takes the blobs that d3d.exe sent over COM1 out of the serial log: pictures (256x256 RGBA) and shaders
import re, sys, os
b = open(sys.argv[1], 'rb').read()
os.makedirs(sys.argv[2], exist_ok=True)
for m in re.finditer(rb'@@PIC ([\w-]+) (\d+)\r*\n', b):
    n = int(m[2])
    d = b[m.end():m.end() + n]
    assert b[m.end() + n:m.end() + n + 1] == b'\r', m[1]
    open(os.path.join(sys.argv[2], m[1].decode()), 'wb').write(d)
    print(m[1].decode(), n)
