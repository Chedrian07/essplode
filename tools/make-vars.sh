#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Make a fresh UEFI variables file at DEST (sh tools/make-vars.sh DEST): copy the edk2-i386 template
# if one is found, else a blank 540672-byte (528 KiB) store of 0xff, the erased-flash contents edk2's
# x86_64 code firmware formats its variable store in on first boot (the size src/q35.h's Q35_VARS_SIZE
# uses; superfast also makes it itself when a -v file is missing or empty). A DEST that already exists
# and is not empty is left untouched, so a machine's vars are never overwritten. Template search: if
# FIRMWARE is set, only $FIRMWARE/edk2-i386-vars.fd; else /opt/homebrew/share/qemu/edk2-i386-vars.fd,
# then an Essplode.app bundle's copy. The result is made writable.
set -eu
[ $# -eq 1 ] || { echo "usage: sh tools/make-vars.sh DEST" >&2; exit 2; }
dest=$1
expand() { # a leading ~ or ~/ only, as Essplode's resolveInputPath expands
    case $1 in
    "~") printf '%s\n' "$HOME" ;;
    "~/"*) printf '%s/%s\n' "$HOME" "${1#~/}" ;;
    *) printf '%s\n' "$1" ;;
    esac
}
if [ -e "$dest" ] && [ ! -f "$dest" ]; then echo "make-vars.sh: $dest is not a regular file" >&2; exit 1; fi
[ -s "$dest" ] && exit 0
template=
if [ -n "${FIRMWARE-}" ]; then
    fwdir=$(expand "$FIRMWARE"); fwdir=${fwdir%/}
    [ -s "$fwdir/edk2-i386-vars.fd" ] && template=$fwdir/edk2-i386-vars.fd
else
    for d in /opt/homebrew/share/qemu /Applications/Essplode.app/Contents/Resources "$HOME/Applications/Essplode.app/Contents/Resources" /Applications/Cumpute.app/Contents/Resources; do
        if [ -s "$d/edk2-i386-vars.fd" ]; then template=$d/edk2-i386-vars.fd; break; fi
    done
fi
dir=$(dirname "$dest"); [ "$dir" = . ] || mkdir -p "$dir"
if [ -n "$template" ]; then
    cp "$template" "$dest" || { echo "make-vars.sh: cannot copy $template to $dest" >&2; exit 1; }
else
    # 132 * 4096 = 540672; 0xff is erased NOR flash here (src/q35.c's flash erase fills the same). POSIX sh has
    # no pipefail, so a dd failure is masked by tr exiting 0; write a temp file in DEST's folder instead and
    # mv it into place only once it is checked to be exactly 540672 bytes, leaving DEST untouched on failure.
    tmpvars=$(mktemp "$dir/.make-vars.XXXXXX") || { echo "make-vars.sh: cannot create a temp file in $dir" >&2; exit 1; }
    trap 'rm -f "$tmpvars"' 0
    trap 'exit 1' 1 2 15
    dd if=/dev/zero bs=4096 count=132 2>/dev/null | LC_ALL=C tr '\000' '\377' > "$tmpvars" || { echo "make-vars.sh: cannot write $dest" >&2; exit 1; } # LC_ALL=C: byte-wise tr (a UTF-8 locale expands \377 to two bytes)
    [ "$(wc -c < "$tmpvars" | tr -d ' ')" = 540672 ] || { echo "make-vars.sh: blank store for $dest is not 540672 bytes" >&2; exit 1; }
    mv "$tmpvars" "$dest" || { echo "make-vars.sh: cannot write $dest" >&2; exit 1; }
fi
chmod u+w "$dest" || { echo "make-vars.sh: cannot make $dest writable" >&2; exit 1; }
