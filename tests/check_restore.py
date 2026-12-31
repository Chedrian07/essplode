# SPDX-License-Identifier: GPL-3.0-only
"""A 2 GiB guest RAM restore: guest/fillrom.S fills the low 2 GiB (every fourth page zero, the rest
recognisable), the machine suspends, a fresh process restores it and suspends again, and every page
of the second snapshot is checked against the pattern. Phase timings come from SF_LOG=1 lines in
src/suspend.c. Run directly (make build/fillrom.bin first); make test runs it only with BIGRESUME=1."""
import ctypes
import os
import re
import struct
import subprocess as sp
import sys
import tempfile
import time
from pathlib import Path

binary = "build/superfast"
rom = Path("build/fillrom.bin")
assert Path(binary).exists() and rom.exists(), "build/superfast and build/fillrom.bin first"
PAGES = (2 << 30) // 4096          # low RAM with -m 2049: 2048 MiB low + 1 MiB high
PATTERN = 0x5a5a5a5a
env = dict(os.environ, HDA_MUTE="1", SF_LOG="1")
line_re = re.compile(r"suspend: (load|save) ram\.(low|high) (\d+) pages, (\d+) nonzero, "
                     r"([\d.]+) ms total \(([\d.]+) ms bitmap, ([\d.]+) ms records\)")

_lc = ctypes.CDLL("/usr/lib/libcompression.dylib")
_lc.compression_decode_buffer.restype = ctypes.c_size_t
_lc.compression_decode_buffer.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                                          ctypes.c_void_p, ctypes.c_int]
COMPRESSION_LZ4 = 0x100


def unpack_lz4(src, n):
    out = ctypes.create_string_buffer(n)
    got = _lc.compression_decode_buffer(out, n, src, len(src), None, COMPRESSION_LZ4)
    assert got == n, (got, n)
    return out.raw[:n]


def phases(text):
    return [dict(kind=k, where=w, pages=int(p), nonzero=int(n), total=float(t), bitmap=float(b), records=float(r))
            for k, w, p, n, t, b, r in line_re.findall(text)]


def run(args, commands, wait_for=None, timeout=180):
    """Start superfast headless, optionally wait for a stdout marker, send commands, expect exit 5."""
    err = tempfile.TemporaryFile()
    t0 = time.monotonic()
    with sp.Popen(args, stdin=sp.PIPE, stdout=sp.PIPE, stderr=err, env=env) as p:
        try:
            got = b""
            if wait_for:
                while wait_for.encode() not in got:
                    if p.poll() is not None or time.monotonic() - t0 > timeout:
                        raise AssertionError(f"no {wait_for!r} from {args}, stdout={got!r}, rc={p.poll()}")
                    chunk = os.read(p.stdout.fileno(), 4096)
                    if chunk:
                        got += chunk
            filled_at = time.monotonic() - t0
            sent_at = time.monotonic()
            p.stdin.write(commands.encode())
            p.stdin.flush()
            rc = p.wait(timeout=timeout)
            wall_after_send = time.monotonic() - sent_at
        finally:
            if p.poll() is None:
                p.kill()
    err.seek(0)
    log = err.read().decode(errors="replace")
    err.close()
    assert rc == 5, (rc, log[-2000:])
    return filled_at, wall_after_send, time.monotonic() - t0, log


def records(f):
    """Yield (tag, offset, length) of a snapshot file, leaving f at each payload."""
    assert f.read(8) == b"SFSNAP1\n"
    while True:
        tag = b""
        while not tag.endswith(b"\0"):
            c = f.read(1)
            if not c:
                return
            tag += c
        length, = struct.unpack("<Q", f.read(8))
        off = f.tell()
        yield tag[:-1].decode(), off, length
        f.seek(off + length)


def verify(path):
    """Every low page of the snapshot must be the fill pattern, or zero when page % 4 == 0 (pages < 16 hold
    the guest's page tables and are skipped); the 1 MiB of high RAM must be all zero."""
    checked = bitmap = None
    with open(path, "rb") as f:
        for tag, off, length in records(f):
            if tag == "ram.low.bitmap":
                bitmap = f.read(length)
                assert length == (PAGES + 7) // 8, length
            elif tag == "ram.high.bitmap":
                assert f.read(length) == bytes(length), "high RAM nonzero"
            elif tag.startswith("ram.0.") or tag.startswith("ramz.0."):
                assert bitmap is not None
                chunk = int(tag.rsplit(".", 1)[1])
                payload = f.read(length)
                if tag.startswith("ramz."):
                    assert length >= 8, (tag, length)
                    orig, = struct.unpack("<Q", payload[:8])
                    data = unpack_lz4(payload[8:], orig)
                    rawlen = orig
                else:
                    data = payload
                    rawlen = length
                hits = 0
                for i in range(4096):
                    p = chunk * 4096 + i
                    if p >= PAGES:
                        break
                    if not bitmap[p // 8] >> (p % 8) & 1:
                        assert p < 16 or p % 4 == 0, f"page {p} unexpectedly in bitmap"
                        continue
                    page = data[hits * 4096:(hits + 1) * 4096]
                    hits += 1
                    if p < 16 or p % 4 == 0:
                        assert p < 16, f"page {p} nonzero but should be zero"
                        continue
                    want = struct.pack("<Q", (p ^ PATTERN) * 0x100000001) * 512
                    assert page == want, f"page {p} content differs"
                assert hits * 4096 == rawlen, (tag, hits, rawlen)
                checked = (checked or 0) + hits
            elif tag.startswith("ram.1.") or tag.startswith("ramz.1."):
                raise AssertionError(f"unexpected {tag}")
    assert bitmap is not None and checked, checked
    return checked


def page_bytes(p):
    return struct.pack("<Q", (p ^ PATTERN) * 0x100000001) * 512


def check_strategies(root):
    """Dense, long-run and sparse-packed chunks (the loader's three read paths) plus an all-zero chunk,
    crafted into a loop-ROM snapshot, restored and re-saved."""
    loop = root / "looprom"
    loop.write_bytes(bytes(16384 - 16) + b"\xfa\xeb\xfe" + bytes(13))
    disk, var = root / "disk2", root / "vars2"
    for f in disk, var:
        f.write_bytes(bytes(65536))
    base = [binary, "-p", "1", "-m", "2049", "-f", str(loop), "-d", str(disk), "-v", str(var)]
    snap0, snap3, crafted = root / "snap0", root / "snap3", root / "crafted"
    run(base, f"suspend {snap0}\n", timeout=60)
    nonzero = {0: list(range(4096)), 1: list(range(100)) + list(range(3996, 4096)), 2: list(range(0, 4096, 2))}
    bitmap = bytearray((PAGES + 7) // 8)
    blob = bytearray()
    for chunk, rels in nonzero.items():
        payload = bytearray()
        for rel in rels:
            p = chunk * 4096 + rel
            bitmap[p // 8] |= 1 << (p % 8)
            payload += page_bytes(p)
        blob += f"ram.0.{chunk}".encode() + b"\0" + struct.pack("<Q", len(payload)) + payload
    data = bytearray(snap0.read_bytes())
    at = data.index(b"ram.low.bitmap\0") + len(b"ram.low.bitmap\0")
    size, = struct.unpack_from("<Q", data, at)
    assert size == len(bitmap)
    data[at + 8:at + 8 + size] = bitmap
    data[at + 8 + size:at + 8 + size] = blob
    crafted.write_bytes(data)
    run([binary, "-r", str(crafted), *base[1:]], f"suspend {snap3}\n", timeout=120)
    seen = {}
    with open(snap3, "rb") as f:
        for tag, off, length in records(f):
            if tag == "ram.low.bitmap":
                got = f.read(length)
                for chunk, rels in nonzero.items():
                    for rel in rels:
                        p = chunk * 4096 + rel
                        assert got[p // 8] >> (p % 8) & 1, (chunk, rel)
                assert got[(3 * 4096) // 8:(4 * 4096) // 8] == bytes(512), "chunk 3 bitmap"
                for rel in (100, 2000, 3995):
                    p = 4096 + rel
                    assert not got[p // 8] >> (p % 8) & 1
            elif tag.startswith("ram.0.") or tag.startswith("ramz.0."):
                chunk = int(tag.rsplit(".", 1)[1])
                payload = f.read(length)
                if tag.startswith("ramz."):
                    orig, = struct.unpack("<Q", payload[:8])
                    payload = unpack_lz4(payload[8:], orig)
                seen[chunk] = payload
    assert set(seen) == set(nonzero), seen.keys()
    for chunk, rels in nonzero.items():
        payload = seen[chunk]
        assert len(payload) == len(rels) * 4096
        for rel in rels[:2] + rels[-2:]:
            p = chunk * 4096 + rel
            at = rels.index(rel) * 4096
            assert payload[at:at + 4096] == page_bytes(p), (chunk, rel)
    print("RESTORE STRATEGIES OK")


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    disk, var = root / "disk", root / "vars"
    snap, snap2 = root / "snap", root / "snap2"
    for f in disk, var:
        f.write_bytes(bytes(65536))
    base = [binary, "-p", "1", "-m", "2049", "-f", str(rom), "-d", str(disk), "-v", str(var)]
    fill_s, suspend_s, _, log1 = run(base, f"suspend {snap}\n", wait_for="FILLED\n")
    size = snap.stat().st_size
    assert size > 0, size
    save = [x for x in phases(log1) if x["kind"] == "save" and x["where"] == "low"]
    assert save, log1[-2000:]
    # The suspend command sits in the pipe until the load finishes and the control loop starts.
    _, restore_s, restore_wall, log2 = run([binary, "-r", str(snap), *base[1:]], f"suspend {snap2}\n", timeout=300)
    snap.unlink()
    load = [x for x in phases(log2) if x["kind"] == "load" and x["where"] == "low"]
    save2 = [x for x in phases(log2) if x["kind"] == "save" and x["where"] == "low"]
    assert load and save2, log2[-2000:]
    checked = verify(snap2)
    print(f"TIMING fill_s={fill_s:.2f} suspend_wall_s={suspend_s:.2f} "
          f"save_low_ms={save[0]['total']:.1f} save_bitmap_ms={save[0]['bitmap']:.1f} save_records_ms={save[0]['records']:.1f} "
          f"restore_wall_s={restore_wall:.2f} after_send_s={restore_s:.2f} "
          f"load_low_ms={load[0]['total']:.1f} load_bitmap_ms={load[0]['bitmap']:.1f} load_records_ms={load[0]['records']:.1f} "
          f"load_nonzero={load[0]['nonzero']} save2_low_ms={save2[0]['total']:.1f}")
    print(f"RESTORE BIG OK snap_bytes={size} checked_pages={checked}")
    check_strategies(root)
