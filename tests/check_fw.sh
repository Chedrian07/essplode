#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Firmware (OVMF) with no disk, headless, must reach the UEFI shell or boot manager within 20 s on 1, 2 and 4 CPUs.
cd "$(dirname "$0")/.." || exit 1
fw=${FW:-/opt/homebrew/share/qemu/edk2-x86_64-code.fd}
[ -f "$fw" ] || { echo "check_fw: no firmware at $fw"; exit 1; }
mkdir -p build
for p in 1 2 4; do
    out=build/check_fw.$p.out
    err=build/check_fw.$p.err
    rm -f "$out" "$err"
    build/superfast -p $p -m 256 -f "$fw" </dev/null >"$out" 2>"$err" &
    pid=$!
    ok=0
    start=$(date +%s)
    while kill -0 $pid 2>/dev/null; do
        if grep -qE 'UEFI Interactive Shell|BdsDxe:.*(No bootable|Boot Manager)|Press any key to enter the Boot Manager Menu' "$out"; then
            ok=1
            break
        fi
        [ $(( $(date +%s) - start )) -ge 20 ] && break
        sleep 0.1
    done
    if [ $ok = 0 ] && grep -qE 'UEFI Interactive Shell|BdsDxe:.*(No bootable|Boot Manager)|Press any key to enter the Boot Manager Menu' "$out"; then
        ok=1
    fi
    took=$(( $(date +%s) - start ))
    kill $pid 2>/dev/null
    wait $pid 2>/dev/null
    if [ $ok = 0 ]; then
        echo "check_fw: $p CPU(s): no shell or boot manager within 20 s" >&2
        cat "$out" "$err" >&2
        exit 1
    fi
    echo "check_fw: $p CPU(s) OK (${took}s)"
    rm -f "$out" "$err"
done
