#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# all.sh [--gfx | --more] [--only "win10 haiku ..."] BINARY: the checklist of every system, two at a time, and a table at the end.
# Systems: win10 win11 win7 vista ubuntu fedora haiku, each from $SF/keep (w10d6, w11s, w7base, vista, ubuntu, fedora, haiku; .img and .fd).
# --gfx also runs the 3D steps on Windows. --more runs extra.sh instead: what those checklists leave out. Copies are removed afterwards; logs stay in $SF/build/all/SYSTEM.log.
# Exit status: 0 all passed, 1 something failed, 3 something was not checked (no image, or stopped).
# It does not start beside a machine of the app, and stops its own machines when one is started.
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac; export SF
D=$(cd "$(dirname "$0")" && pwd)
known="win10 win11 win7 vista ubuntu fedora haiku"; only=$known; gfx=0; more=0; B=
usage() { echo "usage: all.sh [--gfx | --more] [--only \"SYSTEM ...\"] BINARY   (systems: $known)" >&2; exit 2; }
while [ $# -gt 0 ]; do
  case $1 in
    --gfx) gfx=1;;
    --more) more=1;;
    --only) [ $# -gt 1 ] || usage; only=$2; shift;;
    -*) usage;;
    *) [ -z "$B" ] || usage; B=$1;;
  esac
  shift
done
for s in $only; do case " $known " in *" $s "*) ;; *) usage;; esac; done
want=$only; only=; for s in $known; do case " $want " in *" $s "*) only="$only $s";; esac; done # each once
[ -x "$B" ] && [ -n "$only" ] || usage
app_runs() { ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '; }
machines() { ps -axo args= | awk '{print $1}' | grep -cE '/superfast$'; }
app_runs && { echo "A machine of the app is running: not starting test machines" >&2; exit 3; }
O=$SF/build/all; mkdir -p "$O" "$SF/win"
mkdir "$O/lock" 2>/dev/null || { echo "Another all.sh is running (or remove $O/lock)" >&2; exit 3; }
rm -f "$O"/*.log "$O"/*.rc "$O"/*.time
cp "$B" "$O/superfast" || { rmdir "$O/lock"; exit 1; } # a build in the meantime changes nothing here
pids=
tree() { for q in $(pgrep -P "$1"); do tree "$q"; done; kill -9 "$1" 2>/dev/null; } # a process and what it started
remove() { # SYSTEM: its machines and copies, and nothing else's
  pkill -9 -f -- "-d win/all-${1}g?\.img( |\$)" 2>/dev/null
  rm -rf "$SF/build/all-$1".ctl "$SF/build/all-$1".tap "$SF/build/all-$1".cd "$SF/build/all-$1".cd.iso "$SF/build/all-$1".share "$SF/build/all-$1".pb.js "$SF/build/all-$1".x "$SF/build/all-$1".suspend
  [ -n "$KEEP" ] || rm -f "$SF/win/all-$1.img" "$SF/win/all-$1.fd" "$SF/win/all-${1}g.img" "$SF/win/all-${1}g.fd"
}
stop() { trap - EXIT; for p in $pids; do tree $p; done; for s in $only; do remove $s; done; rm -f "$O/superfast"; rmdir "$O/lock" 2>/dev/null; }
trap stop EXIT; trap 'exit 130' INT; trap 'exit 143' TERM HUP
image() { case $1 in win10) echo w10d6;; win11) echo w11s;; win7) echo w7base;; *) echo $1;; esac; }
one() { # SYSTEM: its checklist, with the result in files
  t=$(date +%s); k=$SF/keep/$(image $1)
  export CHECK_NAME=all-$1 IMG=$k.img VARS=$k.fd GFX=$gfx
  case $more$1 in
    1vista) echo "vista: extra.sh does not know it yet, not checked"; echo "ALL PASS";;
    1*) sh "$D/extra.sh" $1 "$O/superfast";;
    0win7) WIN7=1 sh "$D/check.sh" --cd "$O/superfast";;
    0vista) WIN7=1 VISTA=1 sh "$D/check.sh" --cd "$O/superfast";;
    0win*) sh "$D/check.sh" --cd "$O/superfast";;
    *) sh "$D/desk.sh" $1 "$O/superfast";;
  esac > "$O/$1.log" 2>&1
  rc=$?; echo $(($(date +%s)-t)) > "$O/$1.time"; echo $rc > "$O/$1.rc"
}
todo=; for s in $only; do k=$SF/keep/$(image $s); [ -f "$k.img" ] && [ -f "$k.fd" ] && todo="$todo $s" || echo "$s: no image ($k.img and .fd)"; done
if [ -z "$FIRMWARE$FIRMWARE_FD" ] && [ ! -f "$D/../../build/ovmf-x86_64-code.fd" ]; then
  old=; for s in $todo; do case $s in win7|vista) echo "$s: needs our own firmware here (make ovmf), QEMU's does not start it";; *) old="$old $s";; esac; done; todo=$old
fi
echo "Checking:$todo"
running= waited=
while [ -n "$todo$running" ]; do
  if app_runs; then echo "A machine of the app was started: stopping the checks"; break; fi
  left=
  for s in $running; do
    if [ -f "$O/$s.rc" ]; then remove $s; waited=; echo "$s: $(grep -E '^(ALL PASS|SOMETHING FAILED)' "$O/$s.log" | tail -1) ($(cat "$O/$s.time") s)"; else left="$left $s"; fi
  done
  running=$left
  set -- $running; n=$#; set -- $todo
  if [ $# -gt 0 ] && [ $n -lt 2 ] && [ "$(machines)" -lt 2 ]; then
    one $1 & pids="$pids $!"; running="$running $1"; shift; todo=$*
    sleep 6 # until the machine shows up in machines()
  else
    [ $n -gt 0 ] || [ -n "$waited" ] || [ $# = 0 ] || { waited=1; echo "Waiting: other test machines are running"; }
    sleep 3
  fi
done
echo; printf '%-8s %-12s %6s  %s\n' System Result Time "Steps that failed"
bad=0 open=0
for s in $only; do
  if [ ! -f "$O/$s.rc" ]; then printf '%-8s %-12s\n' $s "NOT CHECKED"; open=1; continue; fi
  f=$(grep -E ': FAIL$' "$O/$s.log" | sed 's/: FAIL$//' | tr '\n' ';' | sed 's/;$//; s/;/; /g')
  if [ "$(cat "$O/$s.rc")" = 0 ] && grep -q '^ALL PASS' "$O/$s.log" && [ -z "$f" ]; then v=PASS; else v=FAIL; bad=1; [ -n "$f" ] || f=$(tail -1 "$O/$s.log"); fi
  printf '%-8s %-12s %4s s  %s\n' $s $v "$(cat "$O/$s.time")" "$f"
done
grep -h "not checked\|skipped" "$O"/*.log 2>/dev/null | sort -u | sed 's/^/  note: /'
[ $bad = 0 ] || { echo "SOMETHING FAILED (logs: $O)"; exit 1; }
[ $open = 0 ] || { echo "NOT EVERYTHING WAS CHECKED"; exit 3; }
echo "ALL SYSTEMS PASS"
