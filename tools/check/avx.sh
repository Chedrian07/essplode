#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# avx.sh BINARY: runs avxwin.c in test copies of Windows 11: AVX off, on but hidden (SF_AVX=1), and on (2). About 10 minutes.
# ONLY=2 runs the last alone.
# Needs x86_64-w64-mingw32-gcc. IMG and VARS name another image.
SF=${SF:-$HOME/Library/Caches/superfast-test}; D=$(cd "$(dirname "$0")" && pwd)
export SF IMG=${IMG:-$SF/keep/w11s.img} VARS=${VARS:-$SF/keep/w11s.fd}
case $1 in '') echo "usage: avx.sh BINARY" >&2; exit 2;; /*) B=$1;; *) B=$PWD/$1;; esac
[ ! -d "$SF/build/all/lock" ] || { echo "all.sh is running" >&2; exit 1; }
T=$(mktemp -d) || exit 1; trap 'rm -rf "$T"' EXIT; mkdir "$T/cd"
x86_64-w64-mingw32-gcc -O2 -Wall -mwindows -s "$D/avxwin.c" -o "$T/cd/avxwin.exe" || exit 1
hdiutil makehybrid -quiet -iso -joliet -default-volume-name AVX -o "$T/avx.iso" "$T/cd" || exit 1
one() { # NAME SF_AVX EXPECTED SECONDS (to start Windows)
  n=$1; C=$SF/build/$n.ctl; O=$SF/build/$n.raw; rm -f "$O"
  EXTRA="SF_AVX=$2" CD=$T/avx.iso W='-a -n' M=8192 sh "$D/run.sh" "$n" "$B" >/dev/null 2>&1 & vm=$!
  sleep ${4:-95}; got=
  for a in 1 2 3 4; do
    [ -p "$C" ] && kill -0 $vm 2>/dev/null || break
    echo "key +15b 13 -15b" > "$C"; sleep 5
    printf '%s\n' 'type d:\avxwin.exe' > "$C"; echo "key 1c" > "$C"
    for i in $(seq 25); do sleep 2; got=$(grep -aoE 'avx(ok|bad|ud|fault)[ 0-9a-f]*' "$O" | tail -1); [ -z "$got" ] || break 2; done
    echo "shot $SF/build/$n.ppm" > "$C"; sleep 2; echo "key 01" > "$C"; sleep 3
  done
  [ -p "$C" ] && kill -0 $vm 2>/dev/null && echo quit > "$C"; sleep 8
  pkill -9 -f -- "-d win/$n\.img( |\$)"; rm -f "$SF/win/$n.img" "$SF/win/$n.fd" "$C"
  [ "$got" = "$3" ] && echo "SF_AVX=$2: $got: PASS" || { echo "SF_AVX=$2: ${got:-no answer}, expected $3: FAIL"; return 1; }
}
r=0
if [ "$ONLY" != 2 ]; then
    one avxon 1 avxok & p=$!
    sleep 5; one avxoff 0 avxud; r=$?
    wait $p || r=1
fi
one avxall 2 avxok 300 || r=1 # slow: Windows itself then uses AVX2, which is interpreted
exit $r
