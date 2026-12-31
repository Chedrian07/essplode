#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# tools/perf/jitsum.py against the hand-written logs in tests/fixtures/:
# last run wins (preamble and the periodic JIT_HIST snapshot excluded),
# per-core -s counters summed while shared counters keep the last value,
# --all prints every run, and two logs compare with percent change.
cd "$(dirname "$0")/.." || exit 1
fail=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/check_jitsum.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
want() { grep -Fq -- "$1" "$2" || { echo "check_jitsum: missing: $1"; fail=1; }; }
want_not() { ! grep -Fq -- "$1" "$2" || { echo "check_jitsum: unexpected: $1"; fail=1; }; }
want_re() { grep -Eq -- "$1" "$2" || { echo "check_jitsum: missing pattern: $1"; fail=1; }; }

python3 tools/perf/jitsum.py tests/fixtures/jitsum.log > "$tmp/last" || { echo "check_jitsum: last run failed"; exit 1; }
want 'run: Tue Jan 2 00:00:00 2026' "$tmp/last"
want 'code cache wipes: 3 (blocks 2, code 1)' "$tmp/last"
want 'jit: code cache full (code), wiped: 1100 blocks, 2100 links, 3100 maps, 10.5 MB of code' "$tmp/last"
want 'sound dropouts: 3 lines, 18 dropouts, worst 20 ms late' "$tmp/last"
want 'core stalls: 3' "$tmp/last"
want 'at 30.25 s rip fffff8027180e5c0' "$tmp/last"
want 'at 20.00 s rip deadbeef00112233' "$tmp/last"
want 'at 12.50 s rip fffff8027180e5c0' "$tmp/last"
want_not 'at 999.00 s rip 9999' "$tmp/last"
want 'jit: 2000 blocks, 300 x86 instructions, 200.0 KB of ARM code, 30.0 ms translating, 3 flushes, 6 renumberings, 9 blocks lost to writes, 12 found stale' "$tmp/last"
want 'jit: sh_lock: 66 calls, 69.0 ms waiting for the mutex; 48 code chunks reserved' "$tmp/last"
want 'jit: EX_LINK exits by reason: linked 50, already linked 52, kernel local 54, branch too far 56, dead 58, no block 60, flushed 62' "$tmp/last"
want 'jit: exits: link 108, jump miss 111, interpret 114, irq 117, fault 120, stage 2 123, io 126; MMIO in place 129, all 132; in the VM: pages mapped 135, jumps found 138, links made 141, address space switches 144 (147 records, 150 walks)' "$tmp/last"
want_not '9999 x86 instructions' "$tmp/last"
want_not 'wiped: 999 blocks' "$tmp/last"
want_not 'jit: 7 blocks, 70 x86 instructions' "$tmp/last"

python3 tools/perf/jitsum.py --all tests/fixtures/jitsum.log > "$tmp/all" || { echo "check_jitsum: --all failed"; exit 1; }
want 'run 1/2: Mon Jan 1 00:00:00 2026' "$tmp/all"
want 'run 2/2: Tue Jan 2 00:00:00 2026' "$tmp/all"
want 'code cache wipes: 1 (links 1)' "$tmp/all"
want 'core stalls: 1' "$tmp/all"
want 'at 5.00 s rip 1111111111111111' "$tmp/all"
want 'jit: 7 blocks, 70 x86 instructions, 70.0 KB of ARM code, 7.0 ms translating, 1 flushes, 1 renumberings, 1 blocks lost to writes, 1 found stale' "$tmp/all"
[ "$(grep -c '^log:' "$tmp/all")" = 2 ] || { echo "check_jitsum: --all printed the wrong number of runs"; fail=1; }

python3 tools/perf/jitsum.py tests/fixtures/jitsum.log tests/fixtures/jitsum-b.log > "$tmp/cmp" || { echo "check_jitsum: compare failed"; exit 1; }
want 'B: tests/fixtures/jitsum-b.log (whole file)' "$tmp/cmp"
want_re '^code cache wipes +3 +2 +-33\.3%$' "$tmp/cmp"
want_re '^sound dropouts +18 +9 +-50\.0%$' "$tmp/cmp"
want_re '^core stalls +3 +2 +-33\.3%$' "$tmp/cmp"
want_re '^wipe 3 blocks +1200 +- +-$' "$tmp/cmp"
want 'B: jit: 1000 blocks, 100 x86 instructions' "$tmp/cmp"
want 'change: -50.0%, -66.7%, -50.0%, -66.7%, -66.7%, -66.7%, -66.7%, -66.7%' "$tmp/cmp"
want 'change: -50.0%, -50.0%, -50.0%, -50.0%, -50.0%, -50.0%, -50.0%' "$tmp/cmp"

if python3 tools/perf/jitsum.py tests/fixtures/nope.log > "$tmp/missing.out" 2> "$tmp/missing.err"; then
    echo "check_jitsum: a missing log should fail"
    fail=1
fi
want 'jitsum:' "$tmp/missing.err"

[ $fail -eq 0 ] && echo "jitsum OK"
exit $fail
