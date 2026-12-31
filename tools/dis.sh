#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Disassembles hex words on stdin (as the JIT's TRACE=2 prints them).
tr ' ' '\n' | grep -E '^[0-9a-f]{8}$' | sed 's/^/.inst 0x/' > ${TMPDIR:-/tmp}/superfast-dis.s
xcrun clang -c -target arm64-apple-macos14 -march=armv8.7-a ${TMPDIR:-/tmp}/superfast-dis.s -o ${TMPDIR:-/tmp}/superfast-dis.o && xcrun objdump -d --no-show-raw-insn --mattr=+v8.7a,+lse,+flagm,+altnzcv ${TMPDIR:-/tmp}/superfast-dis.o | tail -n +7
