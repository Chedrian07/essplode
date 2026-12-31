# SPDX-License-Identifier: GPL-3.0-only
"""Exercise a real JIT checkpoint across two separate Hypervisor.framework VMs."""
import os
from pathlib import Path
import struct
import subprocess as sp
import tempfile
import select
import time

os.environ["HDA_MUTE"] = "1"
binary = "build/superfast"
guest = "build/resume.x86"
avx = os.environ.get("SF_AVX", "2")  # run it again with 1 and 0: YMM registers and XCR0 come back too, or there are none
noafp = os.environ.get("SF_NOAFP", "0") != "0" or sp.run(["sysctl", "-n", "hw.optional.arm.FEAT_AFP"], capture_output=True).stdout.strip() != b"1"
other = dict(os.environ, SF_AVX="2" if avx == "0" else "0")  # a machine keeps the AVX it was suspended with

def run(step, args, timeout, **kw):
    try:
        return sp.run(args, timeout=timeout, capture_output=True, **kw)
    except sp.TimeoutExpired as e:
        raise AssertionError(f"{step}: timed out after {timeout}s: cmd={args!r} stdout={e.stdout!r} stderr={e.stderr!r}") from e

def expect(step, r, rc, needle=None):
    assert r.returncode == rc and (needle is None or needle in r.stderr), \
        f"{step}: expected rc={rc}" + (f" and stderr containing {needle!r}" if needle is not None else "") + \
        f", got rc={r.returncode} stdout={r.stdout!r} stderr={r.stderr!r}"

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    path = root / "mid run.snap"
    cmd = [binary, "-p", "4", guest]  # other cores asleep waiting for SIPI
    step = "cold run"
    r = run(step, cmd, 60, stdin=sp.DEVNULL)
    expect(step, r, 0)
    expected = r.stdout
    assert expected == b"running\n6272468dee173c10\n", f"{step}: expected cold output, got stdout={expected!r} stderr={r.stderr!r}"
    def freeze(args, snap, step, first=False, env=None):
        with sp.Popen(args, env=env, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE) as p:
            err = b""
            try:
                prefix = b""
                if first:
                    assert select.select([p.stdout], [], [], 30)[0], f"{step}: timed out after 30s waiting for 'running\\n': cmd={args!r} snap={snap}"
                    prefix = p.stdout.readline()
                    assert prefix == b"running\n", f"{step}: expected 'running\\n', got stdout={prefix!r} cmd={args!r} snap={snap}"
                time.sleep(.05)
                try:
                    rest, err = p.communicate(f"suspend {snap}\n".encode(), timeout=60)
                except sp.TimeoutExpired as e:
                    p.kill()
                    _, err = p.communicate()
                    raise AssertionError(f"{step}: timed out after 60s waiting for suspend {snap} to exit: cmd={args!r} stdout={e.stdout!r} stderr={err!r}") from e
                assert p.returncode == 5 and not rest, f"{step}: suspend {snap}: expected exit 5 and no stdout, got rc={p.returncode} stdout={rest!r} stderr={err!r} cmd={args!r}"
                return prefix
            except BaseException as e:
                if p.poll() is None:
                    p.kill()
                if not err:
                    try:
                        _, err = p.communicate(timeout=5)
                    except Exception:
                        pass
                if isinstance(e, AssertionError) and "stderr=" not in str(e):
                    raise AssertionError(f"{e} | stderr={err!r} cmd={args!r} snap={snap}") from e
                raise
    step = "freeze cold"
    prefix = freeze(cmd, path, step, True)
    assert path.stat().st_size < 4 << 20, f"{step}: snapshot {path} is {path.stat().st_size} bytes, expected < 4 MiB"
    managed = dict(os.environ, CUMPUTE_SUSPEND_FILE=str(path))
    step = "bad restore (wrong CPU count)"
    bad = run(step, [binary, "-r", path, guest], 30, env=managed)
    assert path.exists(), f"{step}: snapshot {path} was consumed by a refused restore"
    expect(step, bad, 1, b"CPU count")
    if avx != "0" and not noafp:
        step = "bad restore (AVX on a chip without FEAT_AFP)"
        bad = run(step, [binary, "-r", path, *cmd[1:]], 30, env=dict(managed, SF_NOAFP="1"))
        assert path.exists(), f"{step}: snapshot {path} was consumed by a refused restore"
        expect(step, bad, 1, b"machine configuration")
    step = "bad restore (SHA switched)"
    bad = run(step, [binary, "-r", path, *cmd[1:]], 30, env=dict(managed, SF_SHA="1" if os.environ.get("SF_SHA") == "0" else "0"))
    assert path.exists(), f"{step}: snapshot {path} was consumed by a refused restore"
    expect(step, bad, 1, b"machine configuration")
    for n in range(2):  # restore mid-run and suspend again
        nxt = root / f"mid run {n + 1}.snap"
        step = f"freeze restore {n + 1}"
        freeze([binary, "-r", path, *cmd[1:]], nxt, step, env=other if n else None)
        path = nxt
        assert path.stat().st_size < 4 << 20, f"{step}: snapshot {path} is {path.stat().st_size} bytes, expected < 4 MiB"
    file_sleep = 25 if avx == "2" else 1
    time.sleep(file_sleep)  # longer than the guest timeout (20s, guest/resume.c), invisible to RDTSC
    step = f"final restore (after {file_sleep}s on disk)"
    r = run(step, [binary, "-r", path, *cmd[1:]], 60, stdin=sp.DEVNULL, env=dict(os.environ, CUMPUTE_SUSPEND_FILE=str(path)))
    expect(step, r, 0)
    suffix = r.stdout
    assert not path.exists(), f"{step}: managed snapshot {path} was not consumed"
    assert prefix + suffix == expected, f"{step}: expected stdout {expected!r}, got prefix+suffix={prefix+suffix!r} stderr={r.stderr!r}"
    print("RESUME OK")

# A reset-vector loop in a disposable 16 KiB ROM exercises firmware init, the
# interpreter, the PCI hole, disk identity and thaw after a failed write.
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    rom, disk, other, var, path = [root / n for n in ("rom", "disk", "other", "vars", "checkpoint")]
    rom.write_bytes(bytes(16384 - 16) + b"\xfa\xeb\xfe" + bytes(13))  # cli; jmp $
    for f in disk, other, var:
        f.write_bytes(bytes(65536))
    def firmware(step, ram, image, *args, commands=""):
        return run(step, [binary, "-i", "-m", str(ram), "-f", rom, "-d", image, "-v", var, *args], 60, input=commands, text=True)
    step = "firmware suspend (bad destinations refused)"
    result = firmware(step, 2049, disk, commands=f"wait 0.05\nsuspend {disk}\nsuspend {root}/missing/file\nsuspend {path}\n")
    expect(step, result, 5, "suspend failed")
    assert disk.read_bytes() == bytes(65536), f"{step}: failed suspend changed disk {disk}"
    assert b"ram.high.bitmap\0" in path.read_bytes(), f"{step}: checkpoint {path} lacks ram.high.bitmap"
    for size, image, reason in [(2048, disk, "RAM size"), (2049, other, "disk path")]:
        step = f"firmware mismatched restore ({reason})"
        result = firmware(step, size, image, "-r", path)
        expect(step, result, 1, reason)
    # An extra disk is part of the machine too: the same file, unchanged, or no resume; and never a destination.
    extra, held = root / "extra", root / "with extra"
    extra.write_bytes(bytes(65536))
    step = "extra disk suspend"
    expect(step, firmware(step, 2049, disk, "-2", extra, commands=f"wait 0.05\nsuspend {extra}\nsuspend {held}\n"), 5, "refusing to replace")
    assert extra.read_bytes() == bytes(65536), f"{step}: failed suspend changed {extra}"
    step = "extra disk restore and re-save"
    expect(step, firmware(step, 2049, disk, "-2", extra, "-r", held, commands=f"wait 0.05\nsuspend {held}\n"), 5)
    for args in ((), ("-2", other), ("-3", extra)):
        step = f"extra disk mismatched restore {args}"
        expect(step, firmware(step, 2049, disk, *args, "-r", held), 1, "extra disk")
    os.utime(extra, (1, 1))
    step = "extra disk changed while suspended"
    expect(step, firmware(step, 2049, disk, "-2", extra, "-r", held), 1, "extra disk")
    step = "extra disk added after suspend"
    expect(step, firmware(step, 2049, disk, "-2", extra, "-r", path), 1, "extra disk")
    # Inject a page at 4 GiB + 4 KiB, then save again from the restored VM.
    # This 16-bit ROM cannot address it. The new payload must come from RAM.
    step = "firmware high-RAM injection"
    data = bytearray(path.read_bytes())
    at = data.index(b"ram.high.bitmap\0") + len(b"ram.high.bitmap\0")
    size, = struct.unpack_from("<Q", data, at)
    assert size == 32, f"{step}: ram.high.bitmap size {size} != 32"
    data[at + 8] = 2
    page = bytes(range(256)) * 16
    record = b"ram.1.0\0" + struct.pack("<Q", len(page)) + page
    data[at + 8 + size:at + 8 + size] = record
    path.write_bytes(data)
    step = "firmware high-RAM restore and re-save"
    result = firmware(step, 2049, disk, "-r", path, commands=f"wait 0.05\nsuspend {path}\n")
    expect(step, result, 5)
    saved = path.read_bytes()
    at = saved.index(b"ram.high.bitmap\0") + len(b"ram.high.bitmap\0")
    bsize, = struct.unpack_from("<Q", saved, at)
    assert saved[at + 8] == 2, f"{step}: injected page lost on re-save (bitmap byte {saved[at + 8]})"
    at = saved.index(b"ramz.1.0\0") + len(b"ramz.1.0\0")
    rsize, = struct.unpack_from("<Q", saved, at)
    osize, = struct.unpack_from("<Q", saved, at + 8)
    assert osize == len(page) and 8 < rsize < len(page) + 8, f"{step}: ramz.1.0 original size {osize} (record {rsize}) != page {len(page)}"
    # The bitmap, original length and actual decoded byte count must agree.
    corrupt = bytearray(saved)
    struct.pack_into("<Q", corrupt, at + 8, len(page) * 2)
    path.write_bytes(corrupt)
    step = "firmware corrupt ramz output size"
    result = firmware(step, 2049, disk, "-r", path)
    expect(step, result, 1, "cannot restore")
    corrupt = bytearray(saved)
    corrupt[at + 8 + rsize:at + 8 + rsize] = b"extra"
    struct.pack_into("<Q", corrupt, at, rsize + 5)
    path.write_bytes(corrupt)
    step = "firmware corrupt ramz trailing byte"
    result = firmware(step, 2049, disk, "-r", path)
    expect(step, result, 1, "cannot restore")
    # A clean record boundary can still cut off the final commit marker.
    path.write_bytes(data[:data.rindex(b"complete\0")])
    step = "firmware truncated complete marker"
    result = firmware(step, 2049, disk, "-r", path)
    expect(step, result, 1, "cannot restore")
    step = "firmware suspend for mtime refusal"
    result = firmware(step, 2049, disk, commands=f"wait 0.05\nsuspend {root}/touch\n")
    expect(step, result, 5)
    st = disk.stat()
    os.utime(disk, ns=(st.st_atime_ns, st.st_mtime_ns + 1000000000))
    step = "firmware disk-mtime refusal"
    result = firmware(step, 2049, disk, "-r", f"{root}/touch")
    assert result.returncode == 1 and "resume refused" in result.stderr and "disk" in result.stderr, \
        f"{step}: expected rc=1 with 'resume refused' and 'disk' in stderr, got rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}"
    print("FIRMWARE RESUME OK")
