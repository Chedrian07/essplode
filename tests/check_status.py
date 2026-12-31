# SPDX-License-Identifier: GPL-3.0-only
"""The status control command: one JSON line on stderr, on a bare guest and on a
firmware guest with a display mode set, a CD inserted/ejected, audio and network
on, and a suspend/resume round trip. Headless: no window is opened."""
import json
import os
from pathlib import Path
import struct
import subprocess as sp
import tempfile

os.environ["HDA_MUTE"] = "1"
binary = "build/superfast"
KEYS = {"cpus", "memory_mib", "uptime_s", "display", "cd", "audio", "net", "trim_mb", "disk_read_bytes", "disk_write_bytes", "suspended"}


def statuses(stderr):
    out = []
    for line in stderr.splitlines():
        if line.startswith("{"):
            out.append(json.loads(line))
    return out


def run(args, commands, timeout=30):
    return sp.run([binary, *args], input=commands, capture_output=True, text=True, timeout=timeout)


def check_keys(s):
    assert set(s) == KEYS, s
    assert s["disk_read_bytes"] == s["disk_write_bytes"] == 0, s
    assert isinstance(s["cpus"], int) and isinstance(s["memory_mib"], int) and isinstance(s["uptime_s"], int), s


# A bare guest: no display, no CD, no audio or network, never resumed.
r = run(["-p", "2", "build/resume.x86"], "status\nquit\n")
assert r.returncode == 0, r
ss = statuses(r.stderr)
assert len(ss) == 1, r.stderr
check_keys(ss[0])
assert ss[0]["cpus"] == 2 and ss[0]["memory_mib"] == 768, ss[0]
assert 0 <= ss[0]["uptime_s"] <= 10, ss[0]
assert ss[0]["display"] is None and ss[0]["cd"] is None, ss[0]
assert ss[0]["audio"] == "off" and ss[0]["net"] == "off" and ss[0]["suspended"] is None, ss[0]
print("BARE STATUS OK")

for drive in ("cd3", "cd4"):
    r = run(["build/resume.x86"], f"{drive} insert missing.iso\n{drive} eject\n{drive} insert\nquit\n")
    assert r.returncode == 0, r
    assert f"{drive} insert missing.iso: " in r.stderr and f"{drive} eject: " in r.stderr, r.stderr
    assert f"usage: {drive} insert PATH or {drive} eject" in r.stderr, r.stderr
print("OPTICAL CONTROL OK")

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve()
    folder = root / "My Docs"
    folder.mkdir()
    settings = root / "machine.json"
    original = {"unknown": [1, {"sound": False}], "share": "legacy"}
    settings.write_text(json.dumps(original))
    env = dict(os.environ, SHARE=f"First={root}", SF_SETTINGS=str(settings))
    def shares(commands):
        r = sp.run([binary, "build/resume.x86"], input=commands + "quit\n", env=env,
                   capture_output=True, text=True, timeout=30)
        assert r.returncode == 0, r
        return r.stderr
    env["TMPDIR"] = str(root)
    log = shares(f"share add /\nshare add {root}\n")
    assert "cannot share root directory" in log and "cannot share drop staging" in log, log
    assert json.loads(settings.read_text()) == original
    log = shares(f"share add {folder}\nshare add {folder}/.\nshare list\nshare remove FIRST\nshare list\n")
    assert f"share: First\t{root}" in log and log.count(f"share: My Docs\t{folder}") == 2, log
    assert "already shared" in log and json.loads(settings.read_text()) == dict(original, shares=[str(folder)])
    env["SHARE"] = str(folder)
    shares("share remove my docs\n")
    assert json.loads(settings.read_text()) == dict(original, shares=[])
    settings.write_text("{")
    assert "temporary" in shares("share remove My Docs\n") and settings.read_text() == "{"
    settings.unlink()
    assert "temporary" in shares("share remove My Docs\n") and not settings.exists()
    env["SHARE"] = ":".join(f"Name{i}={root}" for i in range(8))
    assert "limit of 8" in shares(f"share add {folder}\n")
    print("SHARE CONTROL OK")

# A tiny firmware ROM: gives the VGA a BAR, enables a 640x480x32 Bochs mode
# through ports 1ce/1cf, then loops. It sits just below the reset vector
# (ROM offset 0x3f00 is IP ff00 with CS at ffff0000); the reset vector jumps to it.
ASM = r"""
.code16
.text
.globl _start
_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x3000, %sp
    movl $0x80000810, %eax
    movw $0xcf8, %dx
    outl %eax, %dx
    movl $0xf0000000, %eax
    movw $0xcfc, %dx
    outl %eax, %dx
    movl $0x80000804, %eax
    movw $0xcf8, %dx
    outl %eax, %dx
    movl $7, %eax
    movw $0xcfc, %dx
    outl %eax, %dx
    movw $1, %ax
    movw $0x1ce, %dx
    outw %ax, %dx
    movw $640, %ax
    movw $0x1cf, %dx
    outw %ax, %dx
    movw $2, %ax
    movw $0x1ce, %dx
    outw %ax, %dx
    movw $480, %ax
    movw $0x1cf, %dx
    outw %ax, %dx
    movw $3, %ax
    movw $0x1ce, %dx
    outw %ax, %dx
    movw $32, %ax
    movw $0x1cf, %dx
    outw %ax, %dx
    movw $4, %ax
    movw $0x1ce, %dx
    outw %ax, %dx
    movw $1, %ax
    movw $0x1cf, %dx
    outw %ax, %dx
1:  jmp 1b
"""


def rom_bytes(tmp):
    src = Path(tmp) / "status_rom.S"
    obj = Path(tmp) / "status_rom.o"
    flat = Path(tmp) / "status_rom.bin"
    src.write_text(ASM)
    sp.run(["clang", "-target", "x86_64-elf", "-c", str(src), "-o", str(obj)], check=True)
    sp.run(["python3", "tools/flat.py", "-r", str(obj), str(flat)], check=True)
    code = flat.read_bytes()
    assert 0 < len(code) < 0xf0, len(code)
    rom = bytearray(16384)
    rom[0x3f00:0x3f00 + len(code)] = code
    rom[0x3ff0] = 0xe9
    struct.pack_into("<h", rom, 0x3ff1, 0xff00 - 0xfff3)
    return bytes(rom)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    rom, disk, var = root / "rom", root / "disk", root / "vars"
    rom.write_bytes(rom_bytes(tmp))
    disk.write_bytes(bytes(65536))
    var.write_bytes(bytes(65536))
    # The path exercises JSON escaping (space, quote, backslash) and cd insert.
    cd = root / 'a "b" \\c.iso'
    cd.write_bytes(bytes(4096))
    args = ["-i", "-m", "1024", "-a", "-n", "-c", str(cd), "-f", str(rom), "-d", str(disk), "-v", str(var)]

    cmds = f"wait 1\nstatus\ncd eject\nstatus\ncd insert {cd}\nstatus\nquit\n"
    r = run(args, cmds)
    assert r.returncode == 0, r
    ss = statuses(r.stderr)
    assert len(ss) == 3, r.stderr
    for s in ss:
        check_keys(s)
        assert s["cpus"] == 1 and s["memory_mib"] == 1024, s
        assert s["display"] == "640x480", s
        assert s["audio"] == "on" and s["net"] == "on" and s["suspended"] is None, s
        assert 1 <= s["uptime_s"] <= 60, s
    assert ss[0]["cd"] == str(cd), ss[0]
    assert ss[1]["cd"] is None, ss[1]
    assert ss[2]["cd"] == str(cd), ss[2]
    print("FIRMWARE STATUS OK")

    # Suspend, then resume: suspended names the file it was resumed from, and
    # the display mode and CD path come back with the snapshot.
    snap = root / "session.snap"
    r = run(args, f"wait 1\nsuspend {snap}\n")
    assert r.returncode == 5 and snap.exists(), r
    r = run([*args, "-r", str(snap)], "status\nquit\n")
    assert r.returncode == 0, r
    ss = statuses(r.stderr)
    assert len(ss) == 1, r.stderr
    check_keys(ss[0])
    assert ss[0]["suspended"] == str(snap), ss[0]
    assert ss[0]["display"] == "640x480" and ss[0]["cd"] == str(cd), ss[0]
    assert ss[0]["audio"] == "on" and ss[0]["net"] == "on", ss[0]
    print("RESUMED STATUS OK")
