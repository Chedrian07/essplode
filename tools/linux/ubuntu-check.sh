#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Headless Ubuntu desktop check: sh tools/linux/ubuntu-check.sh BINARY ISO [DISK].
# VARS_TEMPLATE, when set, is copied to a writable vars file; when unset, tools/make-vars.sh makes
# one from $FIRMWARE (a template copy when there is one, else a blank store). FIRMWARE overrides
# /opt/homebrew/share/qemu. Without DISK a fresh sparse 40g disk is made in the temp folder.
# COM1 goes to a file, control commands to a fifo.
usage() {
  echo "usage: sh tools/linux/ubuntu-check.sh BINARY ISO [DISK]" >&2
  echo "VARS_TEMPLATE may name the edk2 variables template (unset: tools/make-vars.sh makes the vars file); FIRMWARE may name the firmware folder" >&2
  exit 2
}
die() { echo "ubuntu-check.sh: $*" >&2; exit 1; }
[ $# -ge 2 ] && [ $# -le 3 ] || usage
B=$1; ISO=$2; DISKARG=${3-}
[ -z "${VARS_TEMPLATE-}" ] || [ -f "$VARS_TEMPLATE" ] || die "VARS_TEMPLATE not found: $VARS_TEMPLATE"
fw=${FIRMWARE:-/opt/homebrew/share/qemu}; fw=${fw%/}
code=$fw/edk2-x86_64-code.fd
[ -f "$code" ] || die "firmware not found: $code (set FIRMWARE=directory)"
case $B in /*) ;; */*) B=$PWD/$B ;; esac
[ -x "$B" ] || die "binary not found or not executable: $B"
case $ISO in /*) ;; *) ISO=$PWD/$ISO ;; esac
[ -f "$ISO" ] || die "ISO not found: $ISO"
if [ -n "$DISKARG" ]; then
  case $DISKARG in /*) ;; *) DISKARG=$PWD/$DISKARG ;; esac
  [ -f "$DISKARG" ] || die "disk not found: $DISKARG"
fi
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
  0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1 ;;
  1) ;;
  *) echo "Cannot check running machines" >&2; exit 1 ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sf-ubuntu.XXXXXX") || exit 1
pid=
cleanup() {
  exec 3>&- 2>/dev/null
  if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
    kill "$pid" 2>/dev/null
    i=0
    while kill -0 "$pid" 2>/dev/null && [ $i -lt 25 ]; do sleep 0.2; i=$((i+1)); done
    kill -9 "$pid" 2>/dev/null
  fi
  [ -n "$pid" ] && wait "$pid" 2>/dev/null
  rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
vars=$tmp/vars.fd
if [ -n "${VARS_TEMPLATE-}" ]; then
  cp "$VARS_TEMPLATE" "$vars" && chmod u+w "$vars" || die "cannot copy $VARS_TEMPLATE"
else
  make_vars=$(dirname "$0")/../make-vars.sh
  if [ -f "$make_vars" ]; then
    LC_ALL=C FIRMWARE=$fw sh "$make_vars" "$vars" || die "cannot make $vars with $make_vars" # LC_ALL=C: make-vars' blank-store tr must emit single 0xff bytes, not UTF-8
  else
    : > "$vars" || die "cannot create $vars" # superfast expands an empty -v file to the blank store itself
  fi
fi
if [ -n "$DISKARG" ]; then
  disk=$DISKARG
else
  disk=$tmp/disk.img
  mkfile -n 40g "$disk" || die "mkfile -n 40g failed"
fi
ctl=$tmp/ctl
out=$tmp/com1
log=$tmp/emulator.log
mkfifo "$ctl" || die "mkfifo failed"
exec 3<>"$ctl" || die "cannot open $ctl"
t0=$(date +%s)
HDA_MUTE=1 "$B" -n -s -p 4 -m 8192 -f "$code" -v "$vars" -d "$disk" -c "$ISO" <>"$ctl" >"$out" 2>"$log" &
pid=$!
shot() { # path
  rm -f "$1"
  printf 'shot %s\n' "$1" >&3 || return 1
  i=0
  while [ ! -s "$1" ]; do
    kill -0 "$pid" 2>/dev/null || return 1
    [ $i -ge 30 ] && return 1
    sleep 0.5; i=$((i+1))
  done
  return 0
}
pair_ok() { # grub.ppm prev.ppm cur.ppm
python3 - "$1" "$2" "$3" <<'PY'
import sys
def load(p):
    d = open(p, "rb").read(); t = []; i = 0
    while len(t) < 4:
        while d[i:i+1].isspace(): i += 1
        j = i
        while not d[j:j+1].isspace(): j += 1
        t.append(d[i:j]); i = j
    return int(t[1]), int(t[2]), d[i+1:]
def shot_fractions(w, h, a):
    n = w * h; dark = 0; splash = 0; white = 0; seen = 0
    for k in range(0, min(len(a), n * 3), 9):
        seen += 1
        r, gg, b = a[k], a[k+1], a[k+2]
        if r + gg + b < 24: dark += 1
        if abs(r - 44) <= 30 and abs(gg) <= 30 and abs(b - 30) <= 30: splash += 1 # Plymouth #2C001E
        if r > 200 and gg > 200 and b > 200: white += 1
    if seen == 0: return 0.0, 0.0, 0.0, False
    ok = dark * 2 < seen and splash * 2 < seen and white * 100 >= seen * 2
    return dark / seen, splash / seen, white / seen, ok
def differs(x, y):
    wa, ha, a = x; wb, hb, b = y
    if wa != wb or ha != hb: return True
    n = wa * ha; changed = 0; seen = 0
    for k in range(0, min(len(a), len(b), n * 3), 9):
        seen += 1
        if abs(a[k] - b[k]) + abs(a[k+1] - b[k+1]) + abs(a[k+2] - b[k+2]) > 24: changed += 1
    return seen > 0 and changed * 100 > seen
g = load(sys.argv[1]); p = load(sys.argv[2]); c = load(sys.argv[3])
pd, ps, pw, pok = shot_fractions(*p); cd, cs, cw, cok = shot_fractions(*c)
print("prev: dark=%.3f splash=%.3f white=%.3f" % (pd, ps, pw))
print("cur: dark=%.3f splash=%.3f white=%.3f" % (cd, cs, cw))
ok = pok and cok and differs(g, p) and differs(g, c)
sys.exit(0 if ok else 1)
PY
}
grub=0; grub_timed_out=0
lim=$(( $(date +%s) + 300 ))
while :; do
  if grep -aqi grub "$out" 2>/dev/null; then grub=1; break; fi
  kill -0 "$pid" 2>/dev/null || break
  if [ "$(date +%s)" -ge "$lim" ]; then grub_timed_out=1; break; fi
  sleep 0.5
done
grub_shot=
if [ "$grub" = 1 ]; then
  if shot "$tmp/grub.ppm"; then grub_shot=$tmp/grub.ppm
  else echo "ubuntu-check: GRUB shot failed" >&2; fi
fi
pass=0; boot_s=-1
if [ "$grub" = 1 ] && [ -n "$grub_shot" ]; then
  start=$(date +%s); prev=; n=0
  while :; do
    now=$(date +%s); left=$((240 - (now - start)))
    [ "$left" -le 0 ] && break
    w=15; [ "$left" -lt "$w" ] && w=$left
    sleep "$w"
    kill -0 "$pid" 2>/dev/null || break
    n=$((n+1)); cur=$tmp/shot-$n.ppm
    if ! shot "$cur"; then prev=; continue; fi
    if [ -n "$prev" ] && pair_ok "$grub_shot" "$prev" "$cur"; then
      pass=1; boot_s=$(( $(date +%s) - start )); break
    fi
    prev=$cur
  done
fi
if [ "$grub" = 1 ]; then
  echo "GRUB on COM1: PASS"
elif [ "$grub_timed_out" = 1 ]; then
  echo "GRUB on COM1: FAIL (timed out after 300 s waiting for GRUB on COM1; this ISO may not print GRUB to COM1, or boot hung before GRUB -- desktop check skipped)"
else
  echo "GRUB on COM1: FAIL (the emulator exited before GRUB appeared on COM1 -- desktop check skipped)"
fi
if [ "$pass" = 1 ]; then
  echo "desktop: PASS (${boot_s} s after GRUB)"
else
  echo "desktop: FAIL (no two consecutive shots 15 s apart, each under 50% dark and under 50% Plymouth splash and at least 2% near-white and different from GRUB, within 240 s)"
fi
elapsed=$(( $(date +%s) - t0 ))
full=$(grep -ac 'jit: code cache full' "$log" 2>/dev/null)
echo "jit: code cache full lines: ${full:-0}"
echo "elapsed: ${elapsed} s"
if kill -0 "$pid" 2>/dev/null; then
  printf 'quit\n' >&3 2>/dev/null
  i=0
  while kill -0 "$pid" 2>/dev/null && [ $i -lt 100 ]; do sleep 0.2; i=$((i+1)); done
fi
if kill -0 "$pid" 2>/dev/null; then
  kill "$pid" 2>/dev/null
  i=0
  while kill -0 "$pid" 2>/dev/null && [ $i -lt 25 ]; do sleep 0.2; i=$((i+1)); done
  kill -9 "$pid" 2>/dev/null
fi
wait "$pid" 2>/dev/null
pid=
grep -aE '^main: [0-9.]+ s,' "$log" 2>/dev/null | head -n 1
grep -aE '^jit: translations|^jit: translation churn' "$log" 2>/dev/null
if [ "$grub" = 1 ] && [ "$pass" = 1 ]; then exit 0; else exit 1; fi
