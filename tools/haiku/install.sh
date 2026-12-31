#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Installs everything for Haiku, straight from the Guest Tools disc: sfagent (copy and paste, window size, drag and drop) and the Mac's shared
# folders. Builds in a temporary folder with Haiku's own compiler. Safe to run again, also to update.
set -eu
SRC=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d /tmp/sftools.XXXXXX)
trap 'rm -rf "$TMP"' EXIT
cp "$SRC"/* "$TMP/"
cd "$TMP"

echo "== Copy and paste, window size, drag and drop"
sh ./build.sh --install

echo "== Shared folders"
LIB=/boot/system/develop/lib/libuserlandfs_haiku_kernel.so
if [ ! -e "$LIB" ]; then
    echo "These need Haiku's userland_fs package, a small download from Haiku."
    pkgman install userland_fs || :
fi
if [ ! -e "$LIB" ]; then
    echo "Skipped: userland_fs is not installed. Run this again to add the shared folders."
    exit 0
fi
MOUNTED=no
if df /Mac 2>/dev/null | grep -qi userlandfs; then MOUNTED=yes; fi
sh ./build-sfshare.sh --install
if [ $MOUNTED = yes ]; then
    echo "The Mac's folders are already open at /Mac. Restart Haiku to use the new version."
elif sh "$HOME/config/non-packaged/bin/sfshare-mount"; then
    echo "The Mac's folders are open at /Mac."
else
    echo "Could not open the Mac's folders now. Share a folder with this machine and turn its network on, then restart Haiku."
fi
