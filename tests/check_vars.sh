#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# tools/make-vars.sh: copies the firmware template when there is one, else makes a blank 540672-byte
# (528 KiB) store of 0xff; never overwrites a non-empty file. Fake firmware only, in a temp folder.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR%/}/check_vars.XXXXXX")
trap 'rm -rf "$tmp"' 0 1 2 15
fail() { echo "check_vars: $*" >&2; exit 1; }
sh -n "$root/tools/make-vars.sh" || fail "make-vars.sh does not parse"
fw=$tmp/fw; emptyfw=$tmp/emptyfw; mkdir -p "$fw" "$emptyfw"
printf 'fake-firmware-vars' > "$fw/edk2-i386-vars.fd"; chmod 444 "$fw/edk2-i386-vars.fd"
FIRMWARE=$fw sh "$root/tools/make-vars.sh" "$tmp/from-template/vars.fd" || fail "copying the template failed"
cmp "$fw/edk2-i386-vars.fd" "$tmp/from-template/vars.fd" || fail "vars.fd is not a copy of the template"
[ -w "$tmp/from-template/vars.fd" ] || fail "the copied vars.fd is not writable"
FIRMWARE=$emptyfw sh "$root/tools/make-vars.sh" "$tmp/blank/vars.fd" || fail "making a blank store failed"
[ "$(stat -f %z "$tmp/blank/vars.fd")" = 540672 ] || fail "blank store is not 540672 bytes: $(stat -f %z "$tmp/blank/vars.fd")"
[ -w "$tmp/blank/vars.fd" ] || fail "the blank vars.fd is not writable"
python3 - "$tmp/blank/vars.fd" <<'PY' || fail "blank store is not all 0xff (erased flash)"
import sys
d = open(sys.argv[1], "rb").read()
sys.exit(0 if len(d) == 540672 and set(d) == {255} else 1)
PY
[ "$(ls -A "$tmp/blank")" = vars.fd ] || fail "making a blank store left a temp file behind: $(ls -A "$tmp/blank")"
LC_ALL=en_US.UTF-8 FIRMWARE=$emptyfw sh "$root/tools/make-vars.sh" "$tmp/utf8/vars.fd" || fail "making a blank store under a UTF-8 locale failed"
[ "$(stat -f %z "$tmp/utf8/vars.fd")" = 540672 ] || fail "blank store under a UTF-8 locale is not 540672 bytes: $(stat -f %z "$tmp/utf8/vars.fd")"
mkdir -p "$tmp/fakebin"
cat > "$tmp/fakebin/dd" <<'EOF'
#!/bin/sh
printf 'short'
exit 1
EOF
chmod +x "$tmp/fakebin/dd"
mkdir -p "$tmp/short"; : > "$tmp/short/vars.fd"
if PATH="$tmp/fakebin:$PATH" FIRMWARE=$emptyfw sh "$root/tools/make-vars.sh" "$tmp/short/vars.fd" 2>/dev/null; then fail "a short blank store (dd failing, masked by tr) was accepted"; fi
[ ! -s "$tmp/short/vars.fd" ] || fail "a failed blank store changed DEST"
[ "$(ls -A "$tmp/short")" = vars.fd ] || fail "a failed blank store left a temp file behind: $(ls -A "$tmp/short")"
mkdir -p "$tmp/dir-vars.fd"
if FIRMWARE=$emptyfw sh "$root/tools/make-vars.sh" "$tmp/dir-vars.fd" 2>/dev/null; then fail "a directory DEST was accepted"; fi
[ -d "$tmp/dir-vars.fd" ] || fail "a directory DEST was removed"
: > "$tmp/empty-vars.fd"
FIRMWARE=$emptyfw sh "$root/tools/make-vars.sh" "$tmp/empty-vars.fd" || fail "filling an empty file failed"
[ "$(stat -f %z "$tmp/empty-vars.fd")" = 540672 ] || fail "an empty file was not made a 540672-byte store"
printf 'keepme' > "$tmp/keep-vars.fd"
FIRMWARE=$fw sh "$root/tools/make-vars.sh" "$tmp/keep-vars.fd" || fail "the helper refused a non-empty file"
[ "$(cat "$tmp/keep-vars.fd")" = keepme ] || fail "the helper overwrote a non-empty vars file"
if sh "$root/tools/make-vars.sh" 2>/dev/null; then fail "no DEST argument was accepted"; fi
echo "check_vars: ok"
