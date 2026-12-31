#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Mounts the folders shared by the Mac at /Mac (or the folder given). Run at login, when the network may not be up yet.
POINT=${1:-/Mac}
URL=http://10.0.2.2/
if df "$POINT" 2>/dev/null | grep -qi userlandfs; then exit 0; fi
end=$(($(date +%s) + 30))
until curl -s -o /dev/null --max-time 2 "$URL"; do # any answer will do
    if [ "$(date +%s)" -ge $end ]; then
        echo "sfshare-mount: no answer from the Mac at $URL" >&2
        exit 1
    fi
    sleep 1
done
mkdir -p "$POINT" && exec mount -t userlandfs -p sfshare "$POINT"
