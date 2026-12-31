#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# tools/linux/make-disk.sh: blank sparse disk, writable vars (a copy of the firmware template when
# there is one, else a blank 540672-byte store) and an Essplode machine.json for an installer ISO;
# refuses bad input and overwriting. Fake ISO and firmware, inside the temp folder only.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR%/}/check_linux.XXXXXX")
trap 'rm -rf "$tmp"' 0 1 2 15
fail() { echo "check_linux: $*" >&2; exit 1; }
fw=$tmp/fw; mkdir -p "$fw"
printf 'fake-firmware-vars' > "$fw/edk2-i386-vars.fd"; chmod 444 "$fw/edk2-i386-vars.fd"
support=$tmp/support
iso="$tmp/my iso \"quoted\".iso"
mkfile -n 64k "$iso"; printf 'CD001' | dd of="$iso" bs=1 seek=32769 conv=notrunc 2>/dev/null
sh "$root/tools/linux/make-disk.sh" --help | grep -q 'installer.iso' || fail "--help does not describe the ISO argument"
[ ! -e "$support" ] || fail "--help created the support folder"
if FIRMWARE=$fw CUM_PUTE_SUPPORT=$support sh "$root/tools/linux/make-disk.sh" "$tmp/nope.iso" 2>"$tmp/err"; then
    fail "a missing ISO was accepted"
fi
grep -q 'ISO not found' "$tmp/err" || fail "a missing ISO was not reported: $(cat "$tmp/err")"
[ ! -e "$support" ] || fail "a missing ISO created the support folder"
if FIRMWARE=$fw CUM_PUTE_SUPPORT=$support sh "$root/tools/linux/make-disk.sh" --size g --name badsize "$iso" 2>"$tmp/err"; then
    fail "a size with no digits was accepted"
fi
[ ! -e "$support" ] || fail "a bad size created the support folder"
(cd "$tmp" && FIRMWARE=$fw CUM_PUTE_SUPPORT=$support SIZE=64m P=2 M=2048 \
    sh "$root/tools/linux/make-disk.sh" 'my iso "quoted".iso') >"$tmp/out" || fail "make-disk failed: $(cat "$tmp/out")"
dir=$support/Machines/my-iso--quoted
[ -f "$dir/disk.img" ] && [ -f "$dir/vars.fd" ] && [ -f "$dir/machine.json" ] || fail "machine files missing in $dir"
cmp "$fw/edk2-i386-vars.fd" "$dir/vars.fd" || fail "vars.fd is not a copy of the template"
[ -w "$dir/vars.fd" ] || fail "vars.fd is not writable"
[ "$(stat -f %z "$dir/disk.img")" = 67108864 ] || fail "disk.img is not 64m"
blocks=$(stat -f %b "$dir/disk.img"); [ $((blocks * 512)) -lt 16777216 ] || fail "disk.img is not sparse ($blocks blocks)"
python3 - "$dir/machine.json" "$iso" <<'PY' || fail "machine.json is wrong"
import json, os, sys
d = json.load(open(sys.argv[1]))
want = {
    "cd": os.path.realpath(sys.argv[2]),
    "cores": 2,
    "diskSize": "64m",
    "display": "1280x800",
    "hz": 60,
    "memory": 2048,
    "name": "my-iso--quoted",
    "network": True,
    "os": "Linux",
    "sound": False,
}
if d != want:
    print("check_linux: machine.json differs\n got:  %r\n want: %r" % (d, want), file=sys.stderr)
    sys.exit(1)
PY
if FIRMWARE=$fw CUM_PUTE_SUPPORT=$support SIZE=64m sh "$root/tools/linux/make-disk.sh" "$iso" 2>"$tmp/err"; then
    fail "a second run overwrote the machine"
fi
grep -q 'already exists' "$tmp/err" || fail "the second run was not refused as an overwrite: $(cat "$tmp/err")"
[ "$(stat -f %z "$dir/disk.img")" = 67108864 ] || fail "the refused run changed disk.img"
iso2=$tmp/other-1.0.iso; mkfile -n 64k "$iso2"; printf 'CD001' | dd of="$iso2" bs=1 seek=32769 conv=notrunc 2>/dev/null
FIRMWARE=$fw sh "$root/tools/linux/make-disk.sh" --dir="$tmp/explicit dir" --sound --no-network \
    sized-machine "$iso2" >"$tmp/out" || fail "NAME ISO with --dir failed: $(cat "$tmp/out")"
python3 - "$tmp/explicit dir/machine.json" "$iso2" <<'PY' || fail "--dir machine.json is wrong"
import json, os, sys
d = json.load(open(sys.argv[1]))
if d["name"] != "sized-machine" or d["cd"] != os.path.realpath(sys.argv[2]) or not d["sound"] or d["network"]:
    print("check_linux: --dir machine.json differs: %r" % d, file=sys.stderr); sys.exit(1)
PY
# No vars template in FIRMWARE (Homebrew's qemu no longer ships one): a blank 540672-byte store instead.
FIRMWARE=$tmp/nofw sh "$root/tools/linux/make-disk.sh" --dir="$tmp/blank machine" blank-machine "$iso2" >"$tmp/out" \
    || fail "a missing firmware template stopped make-disk: $(cat "$tmp/out")"
grep -q 'blank 540672-byte store' "$tmp/out" || fail "the blank-store machine did not say so: $(cat "$tmp/out")"
[ "$(stat -f %z "$tmp/blank machine/vars.fd")" = 540672 ] || fail "blank vars.fd is not 540672 bytes"
[ -w "$tmp/blank machine/vars.fd" ] || fail "blank vars.fd is not writable"
python3 - "$tmp/blank machine/vars.fd" <<'PY' || fail "blank vars.fd is not all 0xff (erased flash)"
import sys
d = open(sys.argv[1], "rb").read()
sys.exit(0 if len(d) == 540672 and set(d) == {255} else 1)
PY
echo "check_linux: ok"
