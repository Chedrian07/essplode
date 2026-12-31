#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# sh usb.sh BINARY: with XHCI=1, in cmd run powershell 'Get-PnpDevice ...' >COM1 and
# Windows lists a Started eXtensible Host Controller and USB Root Hub (pnputil); 'usb list' answers on the host; without XHCI no xHCI controller is listed
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=usb; B=
usage() {
  printf '%s\n' "usage: usb.sh BINARY" >&2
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
L=${TMPDIR:-/tmp}/vm.lock # one test VM at a time across sessions
mkdir "$L" 2>/dev/null || { printf '%s\n' "another test VM holds $L: not starting" >&2; exit 1; }
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit build/$N.txt
vp=
cleanup() {
  rmdir "$L" 2>/dev/null
  [ -n "$vp" ] && pkill -9 -f -- "-d win/$N.img"
}
trap cleanup EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM
C=build/$N.ctl; ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
cnt() { grep -ao "$1" build/$N.raw 2>/dev/null | wc -l | tr -d ' '; }
winrun() { # winrun MARKER CMD: Run cmd /c "CMD" in Windows until MARKER appears in COM1 (up to 3 tries)
  m=$1; shift; b=$(cnt "$m")
  for a in 1 2 3; do
    printf '%s\n' "key +15b 13 -15b" > "$C"; sleep 5
    printf '%s\n' "type cmd /c \"$*\"" > "$C"; printf '%s\n' "key 1c" > "$C"
    for i in $(seq 1 15); do sleep 2; [ "$(cnt "$m")" -gt "$b" ] && return 0; done
    printf '%s\n' "key 01" > "$C"; sleep 5
  done
  return 1
}
blk() { tr -d '\r' < build/$N.raw | sed -n "/^$1$/,/^$2$/p" | grep -av -e "^$1$" -e "^$2$"; }
# Run 1: XHCI on a fresh copy of keep/w11s.img (REUSE=0 in run.sh)
EXTRA='XHCI=1' HDA_MUTE=1 SF_TABLET=0 REUSE=0 W=-n M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
# boot wait as in check.sh: sleep 95, then the fifo/alive/exit check
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  printf '%s\n' "Initial test machine failed to start or exited early" >&2
  pkill -9 -f -- "-d win/$N.img"
  exit 1
fi
out=
if winrun usbdone 'echo usbgo>COM1&pnputil /enum-devices /connected /class USB >COM1&echo usbdone>COM1'; then
  out=$(blk usbgo usbdone)
fi
t=FAIL; h=FAIL
printf '%s\n' "$out" | tr -d '\r' | grep -aA8 'Description: .*eXtensible Host Controller' | grep -q 'Status: *Started' && t=PASS
printf '%s\n' "$out" | tr -d '\r' | grep -aA8 'Description: .*USB Root Hub' | grep -q 'Status: *Started' && h=PASS
r "XHCI=1: OK eXtensible Host Controller in COM1 (build/$N.raw)" $t
r "XHCI=1: OK USB Root Hub in COM1 (build/$N.raw)" $h
# 'usb list' answers on stderr (build/usb.txt): one 'usb: %08x %04x:%04x ...' line per Mac device, or 'usb: no devices found' (usbhost.m scan)
u=FAIL; seen=
printf '%s\n' 'usb list' > "$C"
for i in $(seq 1 15); do
  seen=$(grep -aE '^usb: [0-9a-f]{8} [0-9a-f]{4}:[0-9a-f]{4}|^usb: no devices found$' build/$N.txt 2>/dev/null | tail -1)
  [ -n "$seen" ] && { u=PASS; break; }
  sleep 1
done
printf '%s\n' "usb list saw: ${seen:-none in build/$N.txt}"
r "usb list: Mac device line or 'usb: no devices found' in build/$N.txt" $u
if kill -0 "$vp" 2>/dev/null && [ ! -s build/$N.exit ]; then printf '%s\n' quit > "$C"; sleep 6; fi
pkill -9 -f -- "-d win/$N.img"
for i in $(seq 1 30); do kill -0 "$vp" 2>/dev/null || break; sleep 1; done
# Run 2: without XHCI, again a fresh copy of keep/w11s.img (REUSE=0 in run.sh)
x=FAIL
EXTRA= HDA_MUTE=1 SF_TABLET=0 REUSE=0 W=-n M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  printf '%s\n' "Second test machine failed to start or exited early" >&2
  pkill -9 -f -- "-d win/$N.img"
else
  out=
  if winrun usbdone 'echo usbgo>COM1&pnputil /enum-devices /connected /class USB >COM1&echo usbdone>COM1'; then
    out=$(blk usbgo usbdone)
    printf '%s\n' "$out" | grep -aq 'eXtensible Host Controller' || x=PASS
  fi
  if kill -0 "$vp" 2>/dev/null && [ ! -s build/$N.exit ]; then printf '%s\n' quit > "$C"; sleep 6; fi
  pkill -9 -f -- "-d win/$N.img"
fi
r "without XHCI no eXtensible Host Controller listed in COM1 (build/$N.raw)" $x
[ $ok = 1 ] && echo "ALL PASS" || { echo "SOMETHING FAILED"; exit 1; }
