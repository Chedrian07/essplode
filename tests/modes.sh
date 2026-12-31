# SPDX-License-Identifier: GPL-3.0-only
(time perl -e 'alarm 100; exec @ARGV' build/superfast -s build/modes.x86 > m.sf) 2>&1 | grep -E "real|s,|exits"; sh tools/qemu.sh build/modes.flat > m.q & p=$!; for i in $(seq 100); do sleep 1; kill -0 $p 2>/dev/null || break; done; kill -9 $p 2>/dev/null; wc -l m.sf m.q | head -2
diff m.sf m.q | grep "^<" | cut -d' ' -f2-4 | paste -sd' ' -
