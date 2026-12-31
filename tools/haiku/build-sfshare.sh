#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Builds sfshare inside Haiku. With --install it also mounts the Mac folders at every login (see SHARE.md).
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$DIR"

SYS=${SFSHARE_SYSTEM:-/boot/system}
if [ ! -e "$SYS/develop/lib/libuserlandfs_haiku_kernel.so" ]; then
    echo "Install Haiku's userland_fs package first: pkgman install userland_fs" >&2
    exit 1
fi
g++ -O2 -Wall -Wextra -std=c++17 -fPIC -shared -I"$SYS/develop/headers/os/drivers" sfshare_haiku.cpp \
    -L"$SYS/develop/lib" -luserlandfs_haiku_kernel -lnetwork -o sfshare
echo "Built $DIR/sfshare"

if [ "${1:-}" = "--install" ]; then
    ADDONS="$HOME/config/non-packaged/add-ons/userlandfs"
    BIN="$HOME/config/non-packaged/bin"
    LAUNCH="$HOME/config/settings/boot/launch"
    mkdir -p "$ADDONS" "$BIN" "$LAUNCH"
    rm -f "$ADDONS/sfshare" # a new file: writing into one that is in use would crash the mounted share
    cp sfshare "$ADDONS/sfshare"
    cp sfshare-mount.sh "$BIN/sfshare-mount"
    chmod 755 "$ADDONS/sfshare" "$BIN/sfshare-mount"
    ln -sf "$BIN/sfshare-mount" "$LAUNCH/sfshare-mount"
    [ -e "$HOME/Desktop/Mac" ] || [ -L "$HOME/Desktop/Mac" ] || ln -s /Mac "$HOME/Desktop/Mac" # Tracker shows no icon for it
    echo "Installed. The Mac folders are mounted at every login; to do it now: $BIN/sfshare-mount"
fi
