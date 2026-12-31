#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "$DIR"

g++ -O2 -Wall -Wextra -std=c++17 sfagent.cpp -lbe -lmedia -lnetwork -ltranslation -o sfagent
rc -o sfagent.rsrc sfagent.rdef
xres -o sfagent sfagent.rsrc
rm -f sfagent.rsrc
mimeset -f sfagent

echo "Built $DIR/sfagent"

if [ "${1:-}" = "--install" ]; then
    BIN_DIR="$HOME/config/non-packaged/bin"
    LAUNCH_DIR="$HOME/config/settings/boot/launch"
    mkdir -p "$BIN_DIR" "$LAUNCH_DIR"
    # Quit a running copy and replace the file rather than writing into it: overwriting a running binary crashes it.
    hey application/x-vnd.Superfast-sfagent quit >/dev/null 2>&1 || :
    sleep 1
    rm -f "$BIN_DIR/sfagent"
    cp sfagent "$BIN_DIR/sfagent"
    mimeset -f "$BIN_DIR/sfagent"
    ln -sf "$BIN_DIR/sfagent" "$LAUNCH_DIR/sfagent"
    open "$BIN_DIR/sfagent" >/dev/null 2>&1 || :
    echo "Installed $BIN_DIR/sfagent and linked $LAUNCH_DIR/sfagent (started; it also starts at every login)"
fi
