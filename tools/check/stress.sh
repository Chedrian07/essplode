#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# stress.sh [--starts N] [--long MINUTES] BINARY: cold-boot reliability (--starts) and a long
# session (--long) on fresh copies, driven like check.sh and booted by run.sh (headless,
# HDA_MUTE=1 there, fresh clone unless REUSE=1, which this never uses). Refuses while a
# machine you use is running; IMG/VARS must be disposable test images (see README.md).
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=stress; B=; starts=; long_mins=
usage() {
  echo "usage: stress.sh [--starts N] [--long MINUTES] BINARY" >&2
  exit 2
}
while [ $# -gt 0 ]; do
  case "$1" in
    --starts) [ $# -ge 2 ] || usage; starts=$2; shift 2;;
    --starts=*) starts=${1#--starts=}; shift;;
    --long) [ $# -ge 2 ] || usage; long_mins=$2; shift 2;;
    --long=*) long_mins=${1#--long=}; shift;;
    -*) usage;;
    *) [ -z "$B" ] || usage; B=$1; shift;;
  esac
done
[ -n "$B" ] || usage
[ -n "$starts" ] || [ -n "$long_mins" ] || usage
if [ -n "$starts" ]; then
  case $starts in *[!0-9]*) usage;; esac
  starts=$(printf '%s' "$starts" | sed 's/^0*//'); [ -n "$starts" ] || usage
fi
if [ -n "$long_mins" ]; then
  case $long_mins in *[!0-9]*) usage;; esac
  long_mins=$(printf '%s' "$long_mins" | sed 's/^0*//'); [ -n "$long_mins" ] || usage
fi
case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
    0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
    1) ;;
    *) echo "Cannot check running machines" >&2; exit 1;;
esac
C=build/$N.ctl
STALL_RE='(^|[^[:alpha:]])stall|core stalls over'
vp=; boot_t=; boot_src=; last_shot=0; last_size=0; long_deadline=; fail_reason=
shots=0; resizes=0; stall_base=0
alive() { [ ! -s "build/$N.exit" ] && kill -0 "$vp" 2>/dev/null; }
put() {
  if ! alive || [ ! -p "$C" ]; then fail_reason="VM exited or no control fifo"; return 1; fi
  printf '%s\n' "$1" > "$C"
}
cnt() { grep -ao "$1" "build/$N.raw" 2>/dev/null | wc -l | tr -d ' '; }
stall_count() {
  n=$(grep -a -c -E "$STALL_RE" "build/$N.txt" 2>/dev/null || true)
  case $n in ''|*[!0-9]*) n=0;; esac
  printf '%s\n' "$n"
}
# shot_ok FILE: non-empty PPM that is not (near-)black (at least 10% of pixel bytes non-zero),
# so a boot logo, white on black, does not count as the desktop. check.sh's boot test is
# [ -s ppm ] 95 s after start; this adds the non-black part and polls within 150 s.
shot_ok() {
  [ -s "$1" ] || return 1
  python3 -c '
import sys
try:
 d=open(sys.argv[1],"rb").read(); p=0; t=[]
 while len(t)<4:
  while p<len(d) and d[p:p+1].isspace(): p+=1
  s=p
  while p<len(d) and not d[p:p+1].isspace(): p+=1
  if s==p: sys.exit(1)
  t.append(d[s:p])
 r=d[p+1:]
except Exception:
 sys.exit(1)
sys.exit(0 if r and r.count(0) < 0.9*len(r) else 1)
' "$1" 2>/dev/null
}
start_vm() {
  pkill -9 -f -- "-d win/$N.img" 2>/dev/null || true
  rm -f "build/$N.raw" "build/$N.txt" "build/$N.exit" "build/$N.ppm" "build/$N.marks"
  REUSE=0 W="-a -n" M=8192 IMG="$IMG" VARS="$VARS" sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
  vp=$!
}
stop_vm() {
  if alive && [ -p "$C" ]; then printf '%s\n' quit > "$C"; fi
  i=0; while alive && [ "$i" -lt 8 ]; do sleep 1; i=$((i+1)); done
  pkill -9 -f -- "-d win/$N.img" 2>/dev/null || true
  wait "$vp" 2>/dev/null || true
}
marks_time() {
  [ -s "build/$N.marks" ] || return 1
  awk '$1 == "boot" || $1 == "desktop" || $1 == "end" { t = $3 } END { if (t != "") print t }' "build/$N.marks"
}
wait_desktop() {
  t0=$(date +%s); ddl=$((t0+150))
  while [ "$(date +%s)" -lt "$ddl" ]; do
    alive || return 1
    if [ -p "$C" ]; then
      rm -f "build/$N.ppm"
      put "shot $PWD/build/$N.ppm" || return 1
      i=0; while [ "$i" -lt 10 ] && [ ! -s "build/$N.ppm" ]; do sleep 0.2; i=$((i+1)); done
      if shot_ok "build/$N.ppm"; then
        last_shot=$(date +%s); boot_src=wall; boot_t=$((last_shot-t0))
        mt=$(marks_time 2>/dev/null || true)
        if [ -n "$mt" ]; then boot_t=$mt; boot_src=marks; fi
        return 0
      fi
    fi
    sleep 5
  done
  return 1
}
do_shot() {
  rm -f "build/$N.ppm"
  put "shot $PWD/build/$N.ppm" || return 1
  i=0; while [ "$i" -lt 10 ] && [ ! -s "build/$N.ppm" ]; do sleep 0.2; i=$((i+1)); done
  shots=$((shots+1))
  if shot_ok "build/$N.ppm"; then last_shot=$(date +%s); return 0; fi
  fail_reason="shot $shots all black or missing"; return 1
}
do_resize() {
  case $((resizes % 3)) in
    0) sz="1600 900";;
    1) sz="1000 700";;
    *) sz="1280 800";;
  esac
  put "size $sz" || return 1
  resizes=$((resizes+1)); last_size=$(date +%s)
}
# nap SECONDS (long mode): wait, firing the 30 s shot and the 2 min resize, and failing on
# VM exit or a stall line new since the loop started (stall_base; boot-time lines excluded).
nap() {
  nap_end=$(( $(date +%s) + $1 ))
  while [ "$(date +%s)" -lt "$nap_end" ]; do
    now=$(date +%s)
    if [ -n "$long_deadline" ] && [ "$now" -ge "$long_deadline" ]; then break; fi
    alive || { fail_reason="VM exited"; return 1; }
    if [ "$(stall_count)" -gt "$stall_base" ]; then fail_reason="stall lines in build/$N.txt"; return 1; fi
    if [ $((now-last_shot)) -ge 30 ]; then do_shot || return 1; fi
    now=$(date +%s)
    if [ $((now-last_size)) -ge 120 ]; then do_resize || return 1; fi
    sleep 1
  done
  return 0
}
# sound_check: check.sh's sound step. Returns 0 ok, 1 no sndok within 60 s, 2 VM/stall/shot failure.
sound_check() {
  before=$(cnt sndok)
  put "key +15b 13 -15b" || return 2
  nap 3 || return 2
  put 'type cmd /c "powershell -c Get-PnpDevice -Class AudioEndpoint -Status OK | findstr OK && echo sndok>COM1"' || return 2
  put "key 1c" || return 2
  snd_end=$(( $(date +%s) + 60 ))
  while [ "$(date +%s)" -lt "$snd_end" ]; do
    [ "$(cnt sndok)" -gt "$before" ] && return 0
    now=$(date +%s)
    if [ -n "$long_deadline" ] && [ "$now" -ge "$long_deadline" ]; then break; fi
    nap 2 || return 2
  done
  [ "$(cnt sndok)" -gt "$before" ] && return 0
  return 1
}
close_app() { put "key +38 3e -38" || return 1; nap 3 || return 1; }
overall=0
if [ -n "$starts" ]; then
  passes=0; failures=0; boot_times=
  k=1
  while [ "$k" -le "$starts" ]; do
    start_ok=0
    start_vm
    if wait_desktop; then
      start_ok=1; passes=$((passes+1)); boot_times="$boot_times ${boot_t}s"
      printf 'start %s: PASS boot %ss (%s)\n' "$k" "$boot_t" "$boot_src"
    else
      failures=$((failures+1)); boot_times="$boot_times FAIL"
      printf 'start %s: FAIL boot not seen within 150 s\n' "$k"
    fi
    stop_vm
    if [ "$start_ok" = 0 ] && [ -f "build/$N.txt" ]; then cp "build/$N.txt" "build/stress-fail-$failures.txt"; fi
    k=$((k+1))
  done
  printf 'starts: %s of %s passed, boot times:%s\n' "$passes" "$starts" "$boot_times"
  [ "$passes" = "$starts" ] || overall=1
fi
if [ -n "$long_mins" ]; then
  shots=0; resizes=0; sound_ok=0; sound_try=0; long_ok=1; fail_reason=
  start_vm
  if wait_desktop; then
    long_deadline=$(( $(date +%s) + long_mins * 60 ))
    last_size=$(date +%s); stall_base=$(stall_count)
    while [ "$(date +%s)" -lt "$long_deadline" ]; do
      fail_reason=
      put "key +15b 13 -15b" || { long_ok=0; break; }
      nap 3 || { long_ok=0; break; }
      put "type notepad" || { long_ok=0; break; }
      put "key 1c" || { long_ok=0; break; }
      nap 8 || { long_ok=0; break; }
      close_app || { long_ok=0; break; }
      [ "$(date +%s)" -lt "$long_deadline" ] || break
      sound_try=$((sound_try+1)); sound_check; src=$?
      if [ "$src" = 0 ]; then sound_ok=$((sound_ok+1)); elif [ "$src" = 2 ]; then long_ok=0; break; fi
      [ "$(date +%s)" -lt "$long_deadline" ] || break
      put "key +15b 13 -15b" || { long_ok=0; break; }
      nap 3 || { long_ok=0; break; }
      put 'type explorer shell:AppsFolder\Microsoft.MicrosoftSolitaireCollection_8wekyb3d8bbwe!App' || { long_ok=0; break; }
      put "key 1c" || { long_ok=0; break; }
      nap 45 || { long_ok=0; break; }
      close_app || { long_ok=0; break; }
      nap 2 || { long_ok=0; break; }
    done
  else
    long_ok=0; fail_reason="did not reach desktop within 150 s"; long_deadline=
  fi
  stop_vm
  drop_lines=$(grep -a -c 'dropouts' "build/$N.txt" 2>/dev/null || true)
  case $drop_lines in ''|*[!0-9]*) drop_lines=0;; esac
  hole_lines=$(grep -a -c 'holes' "build/$N.txt" 2>/dev/null || true)
  case $hole_lines in ''|*[!0-9]*) hole_lines=0;; esac
  drop_total=$(awk '/dropouts/ { for (i = 1; i <= NF; i++) if ($i == "dropouts") { s += $(i-1); break } } END { print s+0 }' "build/$N.txt" 2>/dev/null || true)
  case $drop_total in ''|*[!0-9]*) drop_total=0;; esac
  hole_total=$(awk '/holes/ { for (i = 1; i <= NF; i++) if ($i == "holes") { s += $(i-1); break } } END { print s+0 }' "build/$N.txt" 2>/dev/null || true)
  case $hole_total in ''|*[!0-9]*) hole_total=0;; esac
  if [ "$long_ok" = 1 ]; then lres=PASS; else lres=FAIL; overall=1; fi
  why=; [ -z "$fail_reason" ] || why=", reason: $fail_reason"
  printf 'long: %s (%s min): shots %s, resizes %s, sound %s/%s, sound dropouts %s lines (%s total), holes %s lines (%s total), stalls %s%s\n' "$lres" "$long_mins" "$shots" "$resizes" "$sound_ok" "$sound_try" "$drop_lines" "$drop_total" "$hole_lines" "$hole_total" "$(stall_count)" "$why"
fi
exit "$overall"
