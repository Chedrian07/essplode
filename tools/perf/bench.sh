#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Runs every Mac-side benchmark three times, appends medians to perf/history.csv and prints a table.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
make -s build/superfast build/bench.arm build/bench.ros build/bench.x86 build/bench.flat build/rom.bin \
    build/check_jit build/check_interp build/oracle build/x87.ros build/x87.arm >&2
RUNS=${RUNS:-3} COMMIT=$(git rev-parse --short HEAD) DATE=$(date -u +%Y-%m-%dT%H:%M:%SZ) python3 - <<'PY'
import csv, math, os, shutil, statistics, subprocess, sys, time

root = os.getcwd()
runs = int(os.environ.get("RUNS", "3"))
commit = os.environ["COMMIT"]
date = os.environ["DATE"]

bench = [
    ("bench.native", ["build/bench.arm"], None, 0),
    ("bench.rosetta", ["build/bench.ros"], None, 0),
    ("bench.superfast", ["build/superfast", "build/bench.x86"], None, 0),
    ("bench.superfast_no_tso", ["build/superfast", "-t", "build/bench.x86"], None, 0),
]
if shutil.which("qemu-system-x86_64"):
    bench.append(("bench.qemu", ["sh", "tools/qemu.sh", "build/bench.flat"], None, 1))
else:
    print("skipping bench.qemu: qemu-system-x86_64 not found", file=sys.stderr)

tests = [
    ("check_jit", ["build/check_jit", "20000"], None, 0),
    ("check_jit_batch", ["build/check_jit", "20000"], {"BATCH": "1"}, 0),
    ("check_jit_m32", ["build/check_jit", "20000"], {"M32": "1"}, 0),
    ("check_interp", ["build/check_interp", "build/oracle", "200"], None, 0),
    ("x87", ["sh", "-c", "build/x87.ros 1000000 | build/x87.arm 1000000"], None, 0),
]

def geomean_seconds(out):
    vals = []
    for line in out.splitlines():
        parts = line.split("|")
        if len(parts) != 3:
            continue
        try:
            vals.append(int(parts[1]))
        except ValueError:
            pass
    if not vals:
        raise RuntimeError("no benchmark lines in output")
    return math.exp(sum(math.log(v) for v in vals) / len(vals)) / 100000.0

def run_once(argv, env_extra, ok_codes, is_bench):
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    t0 = time.monotonic()
    p = subprocess.run(argv, cwd=root, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    dt = time.monotonic() - t0
    if p.returncode not in ok_codes:
        sys.stderr.write("failed (%d): %s\n%s%s" % (p.returncode, " ".join(argv), p.stdout, p.stderr))
        raise SystemExit(1)
    return geomean_seconds(p.stdout) if is_bench else dt

results = []
for name, argv, env_extra, ok_code in bench + tests:
    is_bench = name.startswith("bench.")
    vals = []
    for i in range(runs):
        print("%s: run %d/%d" % (name, i + 1, runs), file=sys.stderr, flush=True)
        vals.append(run_once(argv, env_extra, (ok_code,), is_bench))
    results.append((name, statistics.median(vals)))

os.makedirs("perf", exist_ok=True)
path = "perf/history.csv"
prev = {}
exists = os.path.exists(path) and os.path.getsize(path) > 0
if exists:
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            if row.get("name") and row.get("commit") != commit:
                try:
                    prev[row["name"]] = float(row["seconds"])
                except (KeyError, TypeError, ValueError):
                    pass
with open(path, "a", newline="") as f:
    w = csv.writer(f, lineterminator="\n")
    if not exists:
        w.writerow(["date", "commit", "name", "seconds"])
    for name, sec in results:
        w.writerow([date, commit, name, "%.6f" % sec])

print("%-24s %10s %10s %8s" % ("benchmark", "seconds", "prev", "change"))
for name, sec in results:
    old = prev.get(name)
    if old is None:
        print("%-24s %10.4f %10s %8s" % (name, sec, "-", "-"))
    else:
        pct = (sec - old) / old * 100.0 if old else 0.0
        print("%-24s %10.4f %10.4f %+7.1f%%" % (name, sec, old, pct))
PY
