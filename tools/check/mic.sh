#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# mic.sh NAME BINARY windows|linux|ubuntu|fedora: test that the emulated microphone (--mic, MIC_FILE)
# records a 1000 Hz half-scale sine cleanly in a guest on a fresh copy of IMG and VARS.
# Usage: IMG=... VARS=... mic.sh NAME BINARY windows|linux|ubuntu|fedora
# WIN7=1 or VISTA=1: the image is Windows 7 or Vista, which get the devices they have drivers for (as in check.sh).
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac; export SF
D=$(cd "$(dirname "$0")" && pwd)
usage() { echo "usage: IMG=... VARS=... mic.sh NAME BINARY windows|linux|ubuntu|fedora" >&2; exit 2; }
[ $# -eq 3 ] || usage
N=$1; B=$2; os=$3
case $N in ''|*/*|.*) echo "mic.sh: NAME must not contain /" >&2; exit 2;; esac
case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
case $os in
  windows)
    IMG=${IMG:-$SF/keep/w11s.img}
    VARS=${VARS:-$SF/keep/w11s.fd}
    ;;
  linux|ubuntu)
    IMG=${IMG:-$SF/keep/ubuntu.img}
    VARS=${VARS:-$SF/keep/ubuntu.fd}
    ;;
  fedora)
    IMG=${IMG:-$SF/keep/fedora.img}
    VARS=${VARS:-$SF/keep/fedora.fd}
    ;;
  *) usage;;
esac
case $IMG in /*) ;; *) IMG=$SF/$IMG;; esac
case $VARS in /*) ;; *) VARS=$SF/$VARS;; esac

cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
  0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
  1) ;;
  *) echo "Cannot check running machines" >&2; exit 1;;
esac

C=build/$N.ctl; L=build/$N.txt; H=$PWD/build/$N.share; pcm=$PWD/build/$N.mic.pcm; iso=$PWD/build/$N.cd.iso; cd=$PWD/build/$N.cd; vp=
tree() { for q in $(pgrep -P "$1"); do tree "$q"; done; kill -9 "$1" 2>/dev/null; }
put() { [ -p "$C" ] && [ ! -s "build/$N.exit" ] && printf '%s\n' "$1" 1<> "$C"; }
cleanup() {
  trap - EXIT
  if [ -n "$vp" ] && kill -0 "$vp" 2>/dev/null; then
    put quit
    i=0; while [ $i -lt 10 ] && kill -0 "$vp" 2>/dev/null; do sleep 1; i=$((i+1)); done
    kill -0 "$vp" 2>/dev/null && tree "$vp"
  fi
  pkill -9 -f -- "-d win/$N\.img( |\$)" 2>/dev/null
  rm -rf "$H" "$pcm" "$iso" "$cd" "$C"
  [ -n "$KEEP" ] || rm -f "win/$N.img" "win/$N.fd"
}
trap cleanup EXIT; trap 'exit 130' INT; trap 'exit 143' TERM HUP

pkill -9 -f -- "-d win/$N\.img( |\$)" 2>/dev/null
mkdir -p win build
rm -rf "$H" "$pcm" "$iso" "build/$N.txt" "build/$N.marks" "build/$N.raw" "build/$N.exit"

# 1 second of 48 kHz mono s16, 1000 Hz sine at half full scale (16384):
# 48000 samples = 1000 exact cycles and 100 exact 10 ms blocks, so MIC_FILE loops seamlessly.
python3 - "$pcm" <<'PY' || exit 1
import math, struct, sys
rate = 48000
buf = bytearray(rate * 2)
for i in range(rate):
    v = int(round(16384.0 * math.sin(2.0 * math.pi * 1000.0 * i / rate)))
    struct.pack_into('<h', buf, i * 2, v)
with open(sys.argv[1], 'wb') as f:
    f.write(buf)
PY

# The disc also gets the C# of t.ps1 as a program of its own, for Vista, which has a compiler but no PowerShell.
rm -rf "$cd"; cp -R "$D/mic-cd" "$cd" || exit 1
sed -n "/^\$code = @'/,/^'@/p" "$D/mic-cd/t.ps1" | sed '1d;$d' > "$cd/t.cs"
[ -s "$cd/t.cs" ] || { echo "mic.sh: no C# found in t.ps1" >&2; exit 1; }
hdiutil makehybrid -quiet -iso -joliet -default-volume-name SFMIC -o "$iso" "$cd" || exit 1

if [ "$os" = windows ]; then
  E="MIC_FILE=$pcm${EXTRA:+ $EXTRA}"
  if [ "${VISTA:-0}" = 1 ]; then E="UHCI=1 NIC=82573 $E"; export P=2; elif [ "${WIN7:-0}" = 1 ]; then E="UHCI=1 $E"; fi
  WFLAGS='-a --mic -n'
else
  mkdir -p "$H"
  cp "$D/mic-cd/t.sh" "$H/t.sh" || exit 1
  : > "$H/out.txt"
  E="VGPU=1 XHCI=1 SHARE=$H MIC_FILE=$pcm${EXTRA:+ $EXTRA}"
  WFLAGS='-w -a --mic -n'
fi

CD="$iso" EXTRA="$E" REUSE=0 W="$WFLAGS" M=${M:-8192} IMG="$IMG" VARS="$VARS" \
  sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!

i=0
while [ $i -lt 300 ]; do
  grep -aq "guest tools: connected" "$L" 2>/dev/null && break
  kill -0 "$vp" 2>/dev/null || break
  sleep 0.5
  i=$((i+1))
done
if ! grep -aq "guest tools: connected" "$L" 2>/dev/null; then
  echo "MIC FAIL: guest tools never connected (see $SF/$L)"
  exit 1
fi
if [ ! -p "$C" ] || [ -s "build/$N.exit" ] || ! kill -0 "$vp" 2>/dev/null; then
  echo "MIC FAIL: machine exited early (see $SF/$L)"
  exit 1
fi

if [ "$os" = windows ]; then
  sleep "${SETTLE:-30}"
  for try in 1 2 3; do
    put "key 01"; sleep 1
    put "key +15b 13 -15b"; sleep 4
    put 'type cmd /c d:\b.cmd'; put "key 1c"
    for j in $(seq 1 15); do
      grep -q "^start" "build/$N.marks" 2>/dev/null && break 2
      sleep 1
    done
  done
  for j in $(seq 1 90); do
    grep -q "^end" "build/$N.marks" 2>/dev/null && break
    kill -0 "$vp" 2>/dev/null || break
    sleep 1
  done
  marks="build/$N.marks"
else
  is_fedora=0
  case $os:$IMG in fedora:*|*:*[Ff]edora*) is_fedora=1;; esac
  sleep "${SETTLE:-15}"
  for try in 1 2 3; do
    if [ "$is_fedora" = 1 ]; then
      # Fedora signs in with its overview open, where Super would close it: the first try
      # types at once, the next ones press Super first.
      [ "$try" = 1 ] || { put "key 15b"; sleep 3; }
      put "type terminal"; sleep 4; put "key 1c"; sleep 7
    else
      put "key +1d +38 14 -38 -1d"; sleep 6
    fi
    put "type sh /mnt/Mac/t.sh /mnt/Mac/out.txt"; sleep 1; put "key 1c"
    for j in $(seq 1 15); do
      grep -q "^@@start" "$H/out.txt" 2>/dev/null && break 2
      sleep 1
    done
    put "key 01"; sleep 2
  done
  for j in $(seq 1 90); do
    grep -q "^@@end" "$H/out.txt" 2>/dev/null && break
    kill -0 "$vp" 2>/dev/null || break
    sleep 1
  done
  sed -n 's/^@@//p' "$H/out.txt" 2>/dev/null > "build/$N.marks"
  marks="build/$N.marks"
fi

put quit
i=0; while [ $i -lt 10 ] && kill -0 "$vp" 2>/dev/null; do sleep 1; i=$((i+1)); done
wait "$vp" 2>/dev/null

if [ -s "$marks" ]; then
  cat "$marks"
else
  echo "(no marks recorded)"
fi

python3 - "$marks" "$os" <<'PY'
import re, sys

try:
    lines = [l.strip() for l in open(sys.argv[1], 'r', encoding='latin1') if l.strip()]
except OSError:
    lines = []

has_start = any(l == 'start' or l.startswith('start ') for l in lines)
has_end = any(l == 'end' or l.startswith('end ') for l in lines)
errors = []
devices = None
peak_l = peak_r = freq = holes = None

for l in lines:
    m = re.match(r'^mic error\s+(.*)$', l)
    if m:
        # Strip trailing two float timestamps added by stamp.py if present.
        msg = re.sub(r'\s+\d+\.\d+\s+\d+\.\d+$', '', m.group(1)).strip()
        errors.append(msg)
        continue
    m = re.match(r'^mic devices\s+(\d+)\b', l)
    if m:
        devices = int(m.group(1))
        continue
    m = re.match(r'^mic peak\s+(\d+)\s+(\d+)\s+freq\s+([0-9.]+)\s+holes\s+(\d+)\b', l)
    if m:
        peak_l = int(m.group(1))
        peak_r = int(m.group(2))
        freq = float(m.group(3))
        holes = int(m.group(4))

reasons = []
if not has_start:
    reasons.append("guest script never started")
elif not has_end:
    reasons.append("guest script did not finish")
if errors:
    reasons.append("; ".join(errors))
if devices is None:
    reasons.append("no device count")
elif devices < 1:
    reasons.append(f"devices {devices} < 1")
if peak_l is None:
    if not errors:
        reasons.append("no measurement")
else:
    # Windows starts 6 dB below the top of the level, which is 0 dB; Linux at the top, +6 dB
    target = 16384.0 if sys.argv[2] == 'windows' else 32690.0
    tol = target * 0.05
    if abs(peak_l - target) > tol:
        reasons.append(f"peak L {peak_l} outside 5% of {target:.0f}")
    if abs(peak_r - target) > tol:
        reasons.append(f"peak R {peak_r} outside 5% of {target:.0f}")
    if abs(freq - 1000.0) > 5.0:
        reasons.append(f"freq {freq:.1f} Hz outside 5 Hz of 1000")
    if holes != 0:
        reasons.append(f"{holes} silence holes >= 5 ms")

if reasons:
    print("MIC FAIL: " + "; ".join(reasons))
    sys.exit(1)
print("MIC PASS")
sys.exit(0)
PY
