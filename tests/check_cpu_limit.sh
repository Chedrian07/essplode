#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# SF_CPU_LIMIT: a busy guest loop gets at most that share of the wall time and not far less, and bad values are refused.
# The share is checked and not the duration: macOS may move a thread that rests a lot to its slower cores, where the same
# loop needs three times the CPU time.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
[ -x "$root/build/superfast" ] && [ -x "$root/build/busy.x86" ] || { echo "check_cpu_limit: run make build/superfast build/busy.x86 first" >&2; exit 1; }
python3 - "$root" <<'PY'
import os, subprocess, sys, time

root = sys.argv[1]
exe = os.path.join(root, "build", "superfast")
guest = os.path.join(root, "build", "busy.x86")

def run(limit=None, env_extra=None):
    env = os.environ.copy()
    env.pop("SF_CPU_LIMIT", None)
    if limit is not None:
        env["SF_CPU_LIMIT"] = str(limit)
    if env_extra:
        env.update(env_extra)
    t = time.monotonic()
    p = subprocess.Popen([exe, guest], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _, status, used = os.wait4(p.pid, 0)
    dt = time.monotonic() - t
    p.returncode = os.waitstatus_to_exitcode(status)
    if p.returncode != 0:
        sys.stderr.write("check_cpu_limit: superfast exited %d\n" % p.returncode)
        sys.exit(1)
    return dt, 100 * (used.ru_utime + used.ru_stime) / dt

for _ in range(4):  # retry: a busy Mac can take time away from a single run
    base = min(run()[0] for _ in range(3))
    t100 = min(run(100)[0] for _ in range(3))
    err = "SF_CPU_LIMIT=100 slower than default" if t100 / base > 1.5 else None
    shares = []
    for lim, lo, hi in ((50, 30, 58), (25, 12, 31), (5, 4, 14)):  # 5 is clamped to 10
        share = run(lim)[1]
        shares.append("%d: %.0f%%" % (lim, share))
        if not lo <= share <= hi:
            err = err or "limit %d got %.0f%% of a core, wanted %d to %d" % (lim, share, lo, hi)
    if not err:
        break
if err:
    sys.stderr.write("check_cpu_limit: " + err + "\n")
    sys.exit(1)

env = os.environ.copy()
env["SF_CPU_LIMIT"] = "10%"
p = subprocess.run([exe, guest], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
if p.returncode != 2:
    sys.stderr.write("check_cpu_limit: bad SF_CPU_LIMIT exited %d, wanted 2\n" % p.returncode)
    sys.exit(1)
print("check_cpu_limit: ok (%s)" % ", ".join(shares))
PY
