#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# usage: mount.sh SFSHARE DAV_SERVE WORKFOLDER. Mounts a share for real and uses it with ordinary programs.
set -eu
SFSHARE=$1 SERVE=$2 W=$3
mkdir -p "$W/root" "$W/m"
mkdir -m 700 "$W/st"
bad=0 n=0
ok() { n=$((n + 1)); }
fail() { n=$((n + 1)); bad=$((bad + 1)); echo "FAIL: $*"; }
yes() { if "$@" 2>"$W/err"; then ok; else fail "$* ($(cat "$W/err"))"; fi; }
no() { # MESSAGE COMMAND...: must fail with that message
    want=$1; shift
    if "$@" >/dev/null 2>"$W/err"; then fail "worked, but should not: $*"
    elif grep -q "$want" "$W/err"; then ok; else fail "$*: $(cat "$W/err")"; fi
}
SRV= FS=
clean() {
    fusermount -u "$W/m" 2>/dev/null || fusermount -uz "$W/m" 2>/dev/null || :
    [ -z "$FS" ] || kill "$FS" 2>/dev/null || :
    [ -z "$SRV" ] || kill "$SRV" 2>/dev/null || :
}
trap clean EXIT
PORT=$((20000 + $$ % 20000))
serve() { "$SERVE" $PORT "$W/root" >/dev/null 2>"$W/serve.err" & SRV=$!; }
serve
for i in 1 2 3 4 5 6 7 8 9 10; do "$SFSHARE" --check "http://127.0.0.1:$PORT/" --staging="$W/st" >/dev/null 2>&1 && break; sleep 0.1; done
"$SFSHARE" -f "http://127.0.0.1:$PORT/" --staging="$W/st" "$W/m" 2>"$W/fs.err" & FS=$!
for i in 1 2 3 4 5 6 7 8 9 10; do grep -q " $W/m fuse" /proc/mounts && break; sleep 0.1; done
grep -q " $W/m fuse" /proc/mounts || { echo "sfshare: could not mount: $(cat "$W/fs.err")"; exit 1; }
M=$W/m R=$W/root

# Copies, trees and archives.
head -c 30000000 /dev/urandom > "$W/big"
yes cp "$W/big" "$M/big file é 100%.bin"
yes cmp "$W/big" "$R/big file é 100%.bin"
yes cmp "$W/big" "$M/big file é 100%.bin"
yes cp -r tests/fixtures tests/sfshare "$M/"
yes diff -r tests/sfshare "$R/sfshare"
yes diff -r tests/fixtures "$M/fixtures"
yes sh -c "tar cf - -C tests sfshare | tar xmf - --no-same-permissions --no-same-owner -C '$M/fixtures'"
yes diff -r tests/sfshare "$R/fixtures/sfshare"
yes rm -r "$M/fixtures" "$M/sfshare"
yes test ! -e "$R/fixtures"
# Editing in place.
yes sh -c "echo one > '$M/t'; echo two >> '$M/t'"
yes test "$(cat "$R/t")" = "one
two"
yes sed -i s/two/three/ "$M/t"
yes grep -q three "$R/t"
yes dd if=/dev/zero of="$M/big file é 100%.bin" bs=1 seek=1000000 count=5 conv=notrunc
yes dd if=/dev/zero of="$W/big" bs=1 seek=1000000 count=5 conv=notrunc
yes cmp "$W/big" "$R/big file é 100%.bin"
yes truncate -s 100 "$M/big file é 100%.bin"
yes test "$(stat -c %s "$R/big file é 100%.bin")" = 100
yes python3 -I - "$M" <<'P'
import mmap, os, sys
p = sys.argv[1] + "/db"
with open(p, "w+b") as f: # what editors and databases do: seek, rewrite, fsync, read back
    f.write(b"a" * 100000); f.seek(50000); f.write(b"b" * 10); f.flush(); os.fsync(f.fileno())
    f.seek(49999); assert f.read(12) == b"a" + b"b" * 10 + b"a"
    f.truncate(60000); assert os.fstat(f.fileno()).st_size == 60000
    os.unlink(p); f.seek(0); assert f.read(3) == b"aaa" # still readable after it was deleted
assert not os.path.exists(p)
with open(p, "wb") as f: f.write(b"m" * 9000)
with open(p, "rb") as f: assert mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)[8999] == ord("m")
os.replace(p, sys.argv[1] + "/t")
P
yes test "$(stat -c %s "$R/t")" = 9000
yes touch "$M/new"
yes mkdir -p "$M/x/y/z"
yes mv "$M/x" "$M/x é"
yes test -d "$R/x é/y/z"
no "not empty" rmdir "$M/x é"
no "File exists" mkdir "$M/x é"
no "No such file" cat "$M/none"
no "not permitted" chmod 600 "$M/t"
yes chmod 644 "$M/t"
no "not supported" touch -d 2001-01-01 "$M/t"
no "Operation not permitted\|not supported\|not implemented" ln -s t "$M/link"
yes test "$(df --output=avail -k "$M" | tail -1)" -gt 1000000

# A disk that fills up in the middle of an upload (here: a limit on the size of the server's files).
kill $SRV; wait $SRV 2>/dev/null || :
(ulimit -f 1000; trap '' XFSZ; exec "$SERVE" $PORT "$R" >/dev/null 2>&1) & SRV=$!
sleep 2.2 # past the short time in which failed connections are not tried again
no "Input/output error" cp "$W/big" "$M/toobig"
yes test "$(stat -c %s "$R/toobig")" = 0
yes sh -c "ls '$W/st/unsaved' | grep -q toobig"
# The server goes away: errors at once, and work goes on when it is back.
kill $SRV; wait $SRV 2>/dev/null || :
no "refused\|reset" cp "$W/big" "$M/gone"
no "refused\|reset" ls "$M/x é"
serve
sleep 2.2
yes cp "$W/big" "$M/back"
yes cmp "$W/big" "$R/back"
yes test "$(find "$R" -name '.sfdav-*' | wc -l)" = 0
yes kill -0 $FS
[ $bad = 0 ] && echo "SFSHARE MOUNT OK: $n checks" || { echo "SFSHARE MOUNT FAILED: $n checks, $bad failed"; exit 1; }
