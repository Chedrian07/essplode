#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Checks the shared-folder client for Haiku (tools/haiku/sfshare*) on Linux, against the real src/dav.c on 127.0.0.1.
# check_haiku.cpp runs the Haiku file system itself, with a stand-in for Haiku's kernel.
#   sh tests/sfshare/check.sh        client checks, then a real mount if this machine has the FUSE 2 library
#   SANITIZE=thread (or address)     adds that sanitizer to the client checks, if the compiler has it
# At most three processes run at once. Temporary files go to TMPDIR, where the large-file check needs 4.1 GB for a moment.
set -eu
cd "$(dirname "$0")/../.."
T=$(mktemp -d "${TMPDIR:-/tmp}/sfshare-check.XXXXXX")
trap 'rm -rf "$T"' EXIT
SAN=${SANITIZE:+-fsanitize=$SANITIZE}
CXX="${CXX:-g++} -std=c++17 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64"

${CC:-gcc} -O1 -g -w $SAN -include tests/sfshare/dav_linux.h tests/dav_serve.c src/dav.c tests/sfshare/dav_linux.c -lpthread -o "$T/dav_serve" &
A=$!
(${CC:-gcc} -O1 -g -w $SAN -include tests/sfshare/dav_linux.h -c src/dav.c -o "$T/dav.o"
 ${CC:-gcc} -O1 -g $SAN -c tests/sfshare/dav_linux.c -o "$T/stub.o"
 $CXX -O1 -g $SAN tests/sfshare/check_sfshare.cpp "$T/dav.o" "$T/stub.o" -lpthread -o "$T/check") &
B=$!
$CXX -O1 -g $SAN -Itests/sfshare/haiku -c tests/sfshare/check_haiku.cpp -o "$T/haiku.o" &
D=$!
$CXX -O2 -Itests/sfshare/fuse2 -c tools/haiku/sfshare.cpp -o "$T/sfshare.o" &
C=$!
wait $A; wait $B; wait $C; wait $D
$CXX $SAN "$T/haiku.o" "$T/dav.o" "$T/stub.o" -lpthread -o "$T/haiku"

group() { # NAME TEST...
    n=$1; shift
    mkdir "$T/$n"
    timeout 100 "$T/check" "$T/$n" "$@" > "$T/$n.txt" 2>&1 || echo "exit $?" >> "$T/$n.txt"
}
group 1 basics names renames links races "odd names" "staging folder" "lost connections" "no staging folder" &
group 2 editing "changed on the Mac" caching "no hangs" "several shares" &
group 3 together large &
wait
mkdir "$T/h"
timeout 100 "$T/haiku" "$T/h" || { echo "sfshare: Haiku file system checks FAILED"; exit 1; }
cat "$T/1.txt" "$T/2.txt" "$T/3.txt"
[ "$(cat "$T"/[123].txt | grep -c '^SFSHARE OK')" = 3 ] || { echo "sfshare: client checks FAILED"; exit 1; }

LIB=
for l in /usr/lib64/libfuse.so.2 /usr/lib/x86_64-linux-gnu/libfuse.so.2 /lib/x86_64-linux-gnu/libfuse.so.2 /usr/lib/libfuse.so.2; do
    [ -z "$LIB" ] && [ -e $l ] && LIB=$l
done
if [ -z "$LIB" ] || [ ! -w /dev/fuse ] || ! command -v fusermount >/dev/null || [ "$(uname -m)" != x86_64 ]; then
    echo "sfshare: client checks passed; NOT mounted (no FUSE 2 library, /dev/fuse or fusermount here)"
    exit 0
fi
$CXX "$T/sfshare.o" "$LIB" -lpthread -o "$T/sfshare"
sh tests/sfshare/mount.sh "$T/sfshare" "$T/dav_serve" "$T/mnt"
