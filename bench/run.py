# SPDX-License-Identifier: GPL-3.0-only
"""Runs the benchmark natively, under Rosetta 2, in superfast and in QEMU; best of n; prints a table in ms."""
import subprocess, sys
n = int(sys.argv[1]) if len(sys.argv) > 1 else 3
cmds = [('native', ['build/bench.arm']), ('Rosetta 2', ['build/bench.ros']), ('superfast', ['build/superfast', 'build/bench.x86']),
        ('no TSO', ['build/superfast', '-t', 'build/bench.x86']), ('QEMU', ['sh', 'tools/qemu.sh', 'build/bench.flat'])]
pick = sys.argv[2].split(',') if len(sys.argv) > 2 else None
res, sums, names = {}, {}, []
for name, c in cmds:
    if pick and name not in pick:
        continue
    for _ in range(1 if name == 'QEMU' else n):
        for l in subprocess.run(c, capture_output=True, text=True).stdout.splitlines():
            if l.count('|') != 2:
                continue
            k, t, s = l.split('|')
            if k not in names:
                names.append(k)
            res[k, name] = min(res.get((k, name), 1e99), int(t) / 100)
            if sums.setdefault(k, s) != s:
                print('DIFFERENT RESULT', name, k, s, sums[k])
cols = [c[0] for c in cmds if not pick or c[0] in pick]
print('%-20s' % '' + ''.join('%12s' % c for c in cols))
g = {c: 1 for c in cols}
for k in names:
    print('%-20s' % k + ''.join('%12.1f' % res.get((k, c), 0) for c in cols))
    for c in cols:
        g[c] *= res.get((k, c), 1) ** (1 / len(names))
print('%-20s' % 'geometric mean' + ''.join('%12.1f' % g[c] for c in cols))
