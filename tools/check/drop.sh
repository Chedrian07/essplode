#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# sh drop.sh BINARY: drop a text file and a folder on the test Windows; check the Desktop copies (MD5 for the 3 MB file)
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=dr; B=
TXT=drophello.txt; FOLD=dropfolder; SUB=sub; BIG=bigdrop.bin; SMALL=smalldrop.txt
usage() {
  printf '%s\n' "usage: drop.sh BINARY" >&2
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
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit build/$N.ppm
H=$(mktemp -d "${TMPDIR:-/tmp}/sfdrop.XXXXXX") || exit 1
vp=
cleanup() {
  [ -n "$vp" ] && pkill -9 -f -- "-d win/$N.img"
  rm -rf "$H"
}
trap cleanup EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM
mkdir -p "$H/$FOLD/$SUB" || exit 1
printf '%s\n' 'droptext-ok-41' > "$H/$TXT" || exit 1
head -c 3000000 /dev/urandom > "$H/$FOLD/$SUB/$BIG" || exit 1
printf '%s\n' 'dropsmall-ok-41' > "$H/$FOLD/$SUB/$SMALL" || exit 1
REUSE=0 W=-n M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
C=build/$N.ctl; ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  printf '%s\n' "Initial test machine failed to start or exited early" >&2
  pkill -9 -f -- "-d win/$N.img"; rm -rf "$H"
  exit 1
fi
cnt() { grep -ao "$1" build/$N.raw 2>/dev/null | wc -l | tr -d ' '; }
winrun() { # winrun MARKER CMD: Run cmd /c "CMD" in Windows until MARKER appears in COM1 (up to 3 tries)
  m=$1; shift; b=$(cnt "$m")
  for a in 1 2 3; do
    echo "key +15b 13 -15b" > $C; sleep 5
    printf '%s\n' "type cmd /c \"$*\"" > $C; echo "key 1c" > $C
    for i in $(seq 1 15); do sleep 2; [ "$(cnt "$m")" -gt "$b" ] && return 0; done
    echo "key 01" > $C; sleep 5
  done
  return 1
}
blk() { tr -d '\r' < build/$N.raw | sed -n "/^$1$/,/^$2$/p" | grep -av -e "^$1$" -e "^$2$"; }
# start sftools from the driver CD as in check.sh: it is what receives the drops
T=${TOOLS_ISO:-$D/../../build/driver.iso}; tools=" (no guest tools)"
if [ -f "$T" ]; then
  T=$(cd "$(dirname "$T")" && pwd)/$(basename "$T")
  echo "cd insert $T" > $C; sleep 12; echo "key 01" > $C; sleep 2
  winrun tooldone 'copy /y d:\sftools.exe %TEMP%\sftools.exe>nul&start %TEMP%\sftools.exe&echo tooldone>COM1' && tools=" (guest tools)"
  echo "cd insert ${CD:-$SF/bench.iso}" > $C; sleep 12; echo "key 01" > $C; sleep 2; echo "key +15b 32 -15b" > "$C"; sleep 2
fi
i=0
while [ "$i" -lt 30 ] && ! grep -aq 'guest tools: connected' build/$N.txt 2>/dev/null; do
  sleep 1; i=$((i+1))
done
grep -aq 'guest tools: connected' build/$N.txt 2>/dev/null || echo "guest tools: not connected after 30 s" >&2
printf '%s\n' "drop 32768 32768 $H/$TXT" > $C; sleep 10
printf '%s\n' "drop 32768 32768 $H/$FOLD" > $C; sleep 20
t=PASS
winrun droptext-ok-41 'type %USERPROFILE%\Desktop\drophello.txt>COM1' || t=FAIL
r "text file on Desktop$tools (contents in build/$N.raw)" $t
want=$(md5 -q "$H/$FOLD/$SUB/$BIG"); got=
winrun md5done 'echo md5go>COM1&certutil -hashfile %USERPROFILE%\Desktop\dropfolder\sub\bigdrop.bin MD5>%TEMP%\dropbig.md5&type %TEMP%\dropbig.md5>COM1&echo md5done>COM1' && got=$(blk md5go md5done | tr -d ' :' | tr 'ABCDEF' 'abcdef' | grep -E '^[0-9a-f]{32}$' | tail -1)
[ -n "$want" ] && [ "$got" = "$want" ] && r "big file in dropped folder (MD5 matches)" PASS || r "big file in dropped folder (MD5 got '${got:-none}', want $want)" FAIL
s=PASS
winrun dropsmall-ok-41 'type %USERPROFILE%\Desktop\dropfolder\sub\smalldrop.txt>COM1' || s=FAIL
r "small file in dropped folder subfolder" $s
w=PASS; how=unknown; ren=
printf '%s\n' 'droptext-ok-42' > "$H/$TXT" || w=FAIL
printf '%s\n' "drop 32768 32768 $H/$TXT" > $C; sleep 10
if winrun dropldone 'echo droplgo>COM1&dir /b %USERPROFILE%\Desktop>COM1&echo dropldone>COM1'; then
  ren=$(blk droplgo dropldone | grep -ai '^drophello.*\.txt$' | grep -avix 'drophello\.txt' | head -1)
  [ -n "$ren" ] && how="renamed to $ren" || how=replaced
else
  w=FAIL
fi
if [ -n "$ren" ]; then
  winrun droptext-ok-42 "type \"%USERPROFILE%\\Desktop\\$ren\">COM1" || w=FAIL
  winrun droptext-ok-41 'type %USERPROFILE%\Desktop\drophello.txt>COM1' || w=FAIL
elif [ "$how" = replaced ]; then
  winrun droptext-ok-42 'type %USERPROFILE%\Desktop\drophello.txt>COM1' || w=FAIL
fi
r "second drop of same name ($how)" $w
if kill -0 "$vp" 2>/dev/null && [ ! -s build/$N.exit ]; then echo quit > $C; sleep 6; fi
pkill -9 -f -- "-d win/$N.img"
rm -rf "$H"
[ $ok = 1 ] && echo "ALL PASS" || { echo "SOMETHING FAILED"; exit 1; }
