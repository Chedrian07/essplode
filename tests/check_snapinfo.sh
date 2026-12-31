#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# snapinfo must list every record, per-prefix totals and the machine fields.
cd "$(dirname "$0")/.." || exit 1
out=$(build/snapinfo build/check_snap.snap) || exit 1
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -qx 'record dev.x 16' || exit 1
printf '%s\n' "$out" | grep -qx 'record ram 100000' || exit 1
printf '%s\n' "$out" | grep -qx 'total dev 16' || exit 1
printf '%s\n' "$out" | grep -qx 'total ram 100000' || exit 1
printf '%s\n' "$out" | grep -q '^machine version 1 ram 3221225472 low 2147483648 high 1073741824 cores 4 disk /tmp/disk.img$' || exit 1
