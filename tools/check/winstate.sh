#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# sh winstate.sh BINARY: the window opens at the size in SF_WINSTATE (1104x720, Retina off), the guest
# follows it, and a clean quit leaves the winstate file unchanged. Windowed on purpose (-w, never fullscreen).
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=wst; B=
usage() {
  printf '%s\n' "usage: winstate.sh BINARY" >&2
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
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit
H=$(mktemp -d "${TMPDIR:-/tmp}/sfwinstate.XXXXXX") || exit 1
vp=
cleanup() {
  rmdir "$L" 2>/dev/null
  [ -n "$vp" ] && pkill -9 -f -- "-d win/$N.img"
  rm -rf "$H"
}
trap cleanup EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM
WS=$H/winstate
printf '%s\n' '1104 720 0' > "$WS" || exit 1
SF_WINSTATE=$WS REUSE=0 W="-w -n" HDA_MUTE=1 M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
C=build/$N.ctl; ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  printf '%s\n' "test machine failed to start or exited early" >&2
  r boot FAIL
else
  r boot PASS
  d=
  for i in $(seq 1 30); do
    [ -s build/$N.exit ] && break
    kill -0 "$vp" 2>/dev/null || break
    printf '%s\n' 'status' > "$C" || break
    sleep 2
    d=$(grep -a '"display":' build/$N.txt 2>/dev/null | tail -1 | sed -n 's/.*"display": "\([^"]*\)".*/\1/p')
    [ "$d" = "1104x720" ] && break
  done
  [ "$d" = "1104x720" ] && r "window size from SF_WINSTATE (status display $d)" PASS || r "window size from SF_WINSTATE (status display '${d:-none}', want 1104x720)" FAIL
  before=$(cat "$WS" 2>/dev/null)
  if [ ! -s build/$N.exit ] && kill -0 "$vp" 2>/dev/null; then printf '%s\n' 'quit' > "$C"; fi
  for i in $(seq 1 30); do [ -s build/$N.exit ] && break; sleep 1; done
  after=$(cat "$WS" 2>/dev/null)
  [ -s build/$N.exit ] && [ "$after" = "$before" ] && [ "$after" = '1104 720 0' ] && r "winstate file unchanged after quit (still '$after')" PASS || r "winstate file unchanged after quit (got '$after', want '1104 720 0')" FAIL
fi
pkill -9 -f -- "-d win/$N.img"
rm -rf "$H"
[ $ok = 1 ] && echo "ALL PASS" || { echo "SOMETHING FAILED"; exit 1; }
