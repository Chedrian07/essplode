#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Runs every bare-metal guest three times headless and prints median wall times.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
make -s build/superfast build/bench.x86 build/smp.x86 build/tri.x86 \
    build/sys.x86 build/kern.x86 build/modes.x86 build/resume.x86 >&2
RUNS=${RUNS:-3} python3 - <<'PY'
import os, selectors, statistics, subprocess, sys, time

root = os.getcwd()
runs = int(os.environ.get("RUNS", "3"))
# name, argv, timeout seconds, stop at this output line instead of waiting for exit
guests = [
    ("bench.x86", ["build/superfast", "build/bench.x86"], 120, None),
    ("bench.x86 no-TSO", ["build/superfast", "-t", "build/bench.x86"], 120, None),
    ("smp.x86 -p 4", ["build/superfast", "-p", "4", "build/smp.x86"], 180, None),
    ("tri.x86 -g", ["build/superfast", "-g", "build/tri.x86"], 30, b"SF3D first 30 packets OK"),
    ("sys.x86", ["build/superfast", "build/sys.x86"], 60, None),
    ("kern.x86", ["build/superfast", "build/kern.x86"], 60, None),
    ("modes.x86", ["build/superfast", "build/modes.x86"], 120, None),
    ("resume.x86", ["build/superfast", "build/resume.x86"], 60, None),
]

def fail(argv, why, out=b"", err=b""):
    sys.stderr.write("failed: %s: %s\n" % (" ".join(argv), why))
    if out:
        sys.stderr.write(out.decode(errors="replace"))
    if err:
        sys.stderr.write(err.decode(errors="replace"))
    raise SystemExit(1)

def run_exit(argv, timeout):
    t0 = time.monotonic()
    try:
        p = subprocess.run(argv, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    except subprocess.TimeoutExpired:
        fail(argv, "timed out after %d s" % timeout)
    dt = time.monotonic() - t0
    if p.returncode != 0:
        fail(argv, "exit %d" % p.returncode, p.stdout, p.stderr)
    return dt

def run_marker(argv, timeout, marker):
    t0 = time.monotonic()
    p = subprocess.Popen(argv, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sel = selectors.DefaultSelector()
    sel.register(p.stdout, selectors.EVENT_READ)
    buf = b""
    dt = None
    deadline = t0 + timeout
    try:
        while dt is None and time.monotonic() < deadline:
            for key, _ in sel.select(timeout=max(0.0, deadline - time.monotonic())):
                chunk = os.read(key.fd, 4096)
                if not chunk:
                    break
                buf += chunk
                if marker in buf:
                    dt = time.monotonic() - t0
                    break
            if p.poll() is not None and dt is None:
                buf += p.stdout.read()
                if marker in buf:
                    dt = time.monotonic() - t0
                break
        if dt is None:
            fail(argv, "no %r within %d s" % (marker.decode(), timeout), buf, p.stderr.read() if p.poll() is not None else b"")
    finally:
        sel.close()
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
    return dt

results = []
for name, argv, timeout, marker in guests:
    vals = []
    for i in range(runs):
        print("%s: run %d/%d" % (name, i + 1, runs), file=sys.stderr, flush=True)
        vals.append(run_marker(argv, timeout, marker) if marker else run_exit(argv, timeout))
    results.append((name, vals))

print("%-20s %10s" % ("guest", "median(s)") + "".join("%10s" % ("run%d" % (i + 1)) for i in range(runs)))
for name, vals in results:
    print("%-20s %10.3f" % (name, statistics.median(vals)) + "".join("%10.3f" % v for v in vals))
PY
