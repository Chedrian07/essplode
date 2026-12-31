#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# work.sh NAME BINARY: times the same work six times in a copy of IMG (default keep/w11s.img, made by
# tools/check/images.sh), which signs in by itself and has the guest tools, and prints the median of each step.
# Better than apps.sh for comparing two builds, because Windows does less of its own beside it. Still, run the builds in
# turns, three times each: a single run is off by up to 10%. Run it alone: other load on the Mac shows.
D=$(cd "$(dirname "$0")" && pwd); N=$1
[ $# -ge 2 ] || { echo "usage: work.sh NAME BINARY" >&2; exit 2; }
case $N in ''|*/*|.*) echo "NAME without /" >&2; exit 2;; esac
case $2 in /*) B=$2;; *) B=$PWD/$2;; esac
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac; export SF
export IMG=${IMG:-$SF/keep/w11s.img} VARS=${VARS:-$SF/keep/w11s.fd}
cd "$SF" || exit 1
mkdir -p build; rm -f "build/$N.cd.iso" "build/$N.txt" "build/$N.marks" "build/$N.raw"
hdiutil makehybrid -quiet -iso -joliet -default-volume-name WORK -o "build/$N.cd.iso" "$D/work-cd" || exit 1
t0=$(date +%s)
CD=$SF/build/$N.cd.iso W='-a -n' M=${M:-8192} sh "$D/../check/run.sh" "$N" "$B" > /dev/null 2>&1 & vp=$!
put() { [ -p "build/$N.ctl" ] && printf '%s\n' "$1" 1<> "build/$N.ctl"; }
for i in $(seq 1 600); do grep -aq "guest tools: connected" "build/$N.txt" 2>/dev/null && break; kill -0 $vp 2>/dev/null || break; sleep 0.5; done
grep -aq "guest tools: connected" "build/$N.txt" 2>/dev/null || { put quit; echo "the guest tools never connected, see $SF/build/$N.txt" >&2; exit 1; }
echo "desktop $(( $(date +%s) - t0 )) s"
sleep "${SETTLE:-60}"
for t in 1 2 3; do # the Run box can open late and miss the first letters
    put "key 01"; sleep 1; put "key +15b 13 -15b"; sleep 4; put 'type cmd /c d:\b.cmd'; put "key 1c"
    for i in $(seq 1 15); do grep -q "^start" "build/$N.marks" 2>/dev/null && break 2; sleep 1; done
done
for i in $(seq 1 480); do grep -q "^end" "build/$N.marks" 2>/dev/null && break; kill -0 $vp 2>/dev/null || break; sleep 1; done
put quit; wait $vp; rm -f "win/$N.img" "win/$N.fd" "build/$N.cd.iso"
python3 - "$N" <<'P'
import statistics, sys
d = {}
for l in open(f"build/{sys.argv[1]}.marks"):
    a = l.split()
    if len(a) > 2 and a[0] == 'work': d.setdefault(a[1], []).append(int(a[2]))
for k, v in d.items(): print("%-8s %6d ms   %s" % (k, statistics.median(v), ' '.join(map(str, v))))
P
