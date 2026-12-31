#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# sh trim.sh BINARY: TRIM checks on the test copy (headless): DisableDeleteNotify=0, disk MediaType SSD, and trim_mb up at least 400 after deleting a 512 MB file (du -k of the image printed for information).
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=ck; B=
usage() {
  echo "usage: trim.sh BINARY" >&2
  exit 2
}
for a in "$@"; do
  case $a in
    -*) usage;;
    *) [ -z "$B" ] || usage; B=$a;;
  esac
done
[ -n "$B" ] || usage
case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
    0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
    1) ;;
    *) echo "Cannot check running machines" >&2; exit 1;;
esac
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit build/$N.ppm build/$N.sol.ppm
REUSE=0 W=-n M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
C=build/$N.ctl; ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
cleanup() { pkill -9 -f -- "-d win/$N.img" 2>/dev/null || true; [ -n "$vp" ] && kill $vp 2>/dev/null; wait $vp 2>/dev/null; true; }
trap cleanup EXIT
trap 'exit 1' INT TERM
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  echo "Initial test machine failed to start or exited early" >&2
  pkill -9 -f -- "-d win/$N.img"
  exit 1
fi
cnt() { grep -ao "$1" build/$N.raw 2>/dev/null | wc -l | tr -d ' '; }
winrun() { # winrun MARKER CMD [TRIES]: Run cmd /c "CMD" in Windows until MARKER appears in COM1 (default 3 tries)
  m=$1; c=$2; t=3; [ $# -gt 2 ] && t=$3; b=$(cnt "$m")
  for a in $(seq 1 $t); do
    echo "key +15b 13 -15b" > $C; sleep 5
    printf '%s\n' "type cmd /c \"$c\"" > $C; echo "key 1c" > $C
    for i in $(seq 1 15); do sleep 2; [ "$(cnt "$m")" -gt "$b" ] && return 0; done
    echo "key 01" > $C; sleep 5
  done
  return 1
}
winrun tdone 'fsutil behavior query DisableDeleteNotify>%TEMP%\t.txt&type %TEMP%\t.txt>COM1&echo tdone>COM1'
grep -aq 'NTFS DisableDeleteNotify = 0' build/$N.raw && r "TRIM (NTFS DisableDeleteNotify = 0)" PASS || r "TRIM (NTFS DisableDeleteNotify = 0)" FAIL
winrun ssdone 'powershell -c (Get-PhysicalDisk).MediaType>%TEMP%\m.txt&type %TEMP%\m.txt>COM1&echo ssdone>COM1'
grep -aq SSD build/$N.raw && r "SSD (Get-PhysicalDisk MediaType SSD)" PASS || r "SSD (Get-PhysicalDisk MediaType SSD)" FAIL
d1=$(du -k win/$N.img | awk '{print $1}'); d1=${d1:-0}
# 512 MB of real data in 8 chunks of 64 MiB (67108864 random bytes each) into %TEMP%\big.bin via %TEMP%\w.ps1:
# one OpenWrite stream writes all 8 chunks (the old per-chunk append call is not in PowerShell 5.1), SetLength(0) clears any old
# big.bin first, and w.ps1 exits 1 unless big.bin is exactly 536870912 bytes. mkps writes w.ps1 one line per
# winrun, each with its own marker (ps1..ps8, the first with >) and one try only, so a failed append is never
# retried (no line lands twice); instead one rebuild winrun rewrites the whole file with a single > line.
mkps() {
  winrun ps1 'echo $b=New-Object byte[] 67108864>%TEMP%\w.ps1&echo ps1>COM1' 1 || return 1
  winrun ps2 'echo $r=New-Object Random>>%TEMP%\w.ps1&echo ps2>COM1' 1 || return 1
  winrun ps3 'echo $p=Join-Path $env:TEMP big.bin>>%TEMP%\w.ps1&echo ps3>COM1' 1 || return 1
  winrun ps4 'echo $f=[IO.File]::OpenWrite($p)>>%TEMP%\w.ps1&echo ps4>COM1' 1 || return 1
  winrun ps5 'echo $f.SetLength(0)>>%TEMP%\w.ps1&echo ps5>COM1' 1 || return 1
  winrun ps6 'echo for($i=1;$i -le 8;$i++){$r.NextBytes($b);$f.Write($b,0,$b.Length)}>>%TEMP%\w.ps1&echo ps6>COM1' 1 || return 1
  winrun ps7 'echo $f.Close()>>%TEMP%\w.ps1&echo ps7>COM1' 1 || return 1
  winrun ps8 'echo if((Get-Item $p).Length -ne 536870912){exit 1}>>%TEMP%\w.ps1&echo ps8>COM1' 1 || return 1
}
psok=1; mkps || { psok=0; winrun psa 'echo $b=New-Object byte[] 67108864;$r=New-Object Random;$p=Join-Path $env:TEMP big.bin;$f=[IO.File]::OpenWrite($p);$f.SetLength(0);for($i=1;$i -le 8;$i++){$r.NextBytes($b);$f.Write($b,0,$b.Length)};$f.Close()>%TEMP%\w.ps1&echo psa>COM1' && psok=1; }
bigok=0
if [ $psok = 1 ]; then # launch w.ps1 once, then only wait 180 s for bigdone: never re-launch it (it would race itself on big.bin)
  b=$(cnt bigdone); echo "key +15b 13 -15b" > $C; sleep 5
  printf '%s\n' 'type cmd /c "powershell -noprofile -executionpolicy bypass -file %TEMP%\w.ps1&&echo bigdone>COM1"' > $C; echo "key 1c" > $C
  for i in $(seq 1 90); do sleep 2; [ "$(cnt bigdone)" -gt "$b" ] && { bigok=1; break; }; done
fi
[ $bigok = 1 ] && r "big.bin (512 MB written)" PASS || r "big.bin (512 MB written)" FAIL
sleep 10
d2=$(du -k win/$N.img | awk '{print $1}'); d2=${d2:-0}
trimmb() { # trimmb: send status and print trim_mb from the last status line in build/$N.txt
  b=$(grep -ac '"trim_mb":' build/$N.txt 2>/dev/null || true)
  echo status > $C
  for i in $(seq 1 10); do
    sleep 1
    [ "$(grep -ac '"trim_mb":' build/$N.txt 2>/dev/null || true)" -gt "${b:-0}" ] && break
  done
  grep -a '"trim_mb":' build/$N.txt 2>/dev/null | tail -n 1 | sed -n 's/.*"trim_mb": \([0-9][0-9]*\.[0-9]\).*/\1/p'
}
t0=$(trimmb); t0=${t0:-0}
winrun deldone 'cmd /c del %TEMP%\big.bin&echo deldone>COM1'
t1=$t0; s=FAIL; e=0; w=$(date +%s)
while [ $e -lt 90 ]; do
  sleep 5
  t1=$(trimmb); t1=${t1:-$t0}
  e=$(( $(date +%s) - w ))
  awk -v x="$t0" -v y="$t1" 'BEGIN{exit !(y-x>=400)}' && { s=PASS; break; }
done
d3=$(du -k win/$N.img | awk '{print $1}'); d3=${d3:-0}
echo "trim_mb before=$t0 after=$t1 seconds=$e; du -k win/$N.img before=$d1 with-big.bin=$d2 after=$d3"
r "trim_mb rose at least 400 after delete" $s
echo quit > $C; sleep 6; pkill -9 -f -- "-d win/$N.img"
[ $ok = 1 ] && echo "ALL PASS" || { echo "SOMETHING FAILED"; exit 1; }
