#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# apps.sh NAME BINARY: times startup and the start of common programs (cold, then warm) in a copy of IMG (default keep/w11s.img,
# made by tools/check/images.sh), which signs in by itself and has the guest tools. Run it alone: other load on the Mac shows.
# "desktop" is the time from power on until the guest tools connect. SETTLE (default 60 s) is the wait after that.
D=$(cd "$(dirname "$0")" && pwd); N=$1
[ $# -ge 2 ] || { echo "usage: apps.sh NAME BINARY" >&2; exit 2; }
case $N in ''|*/*|.*) echo "NAME without /" >&2; exit 2;; esac
case $2 in /*) B=$2;; *) B=$PWD/$2;; esac
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac; export SF
export IMG=${IMG:-$SF/keep/w11s.img} VARS=${VARS:-$SF/keep/w11s.fd}
cd "$SF" || exit 1
mkdir -p build; rm -f "build/$N.cd.iso" "build/$N.txt" "build/$N.marks" "build/$N.raw"
hdiutil makehybrid -quiet -iso -joliet -default-volume-name APPS -o "build/$N.cd.iso" "$D/apps-cd" || exit 1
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
import sys
n=sys.argv[1]; d={}; o=[]
for l in open(f"build/{n}.marks"):
    a=l.split()
    if len(a)<3 or a[0] not in ('app','warm'): continue
    k=a[0]; name=a[1]
    if name not in d: d[name]={'app':('-','-'),'warm':('-','-')}; o.append(name)
    if a[2]=='missing': d[name][k]=('missing','missing')
    elif len(a)>5: d[name][k]=(a[3],a[5])
print("%-10s %10s %11s %15s %16s" % ("app","window ms","settled ms","warm window ms","warm settled ms"))
for name in o: print("%-10s %10s %11s %15s %16s" % (name, *d[name]['app'], *d[name]['warm']))
P
