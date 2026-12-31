# SPDX-License-Identifier: GPL-3.0-only
# compare.py OFF ON: the answers of two runs of avxapps.sh side by side. Exit status 1 when one is wrong or missing.
# A picture or sound may differ by a rounding (programs use other formulas with AVX2): its 64 fields may be 2 of 255 apart.
import array, os, struct, sys
def load(d):
    r = {}
    for l in open(d + '/lines.txt', errors='replace'):
        w = l.split()
        if len(w) >= 2: r.setdefault(w[0], w[1:]) if w[0] != 'crash' else r.setdefault('crash ' + w[1], ['1', '0'])
    return r
def ulp(a, b): # units in the last place between two doubles
    k = lambda x: (lambda i: i if i >= 0 else -(i & (1 << 63) - 1))(struct.unpack('<q', struct.pack('<d', x))[0])
    return abs(k(a) - k(b))
A, B = load(sys.argv[1]), load(sys.argv[2]); bad = same = near = none = 0; t0 = t1 = 0
if A.get('cpu-avx2', [''])[0] != 'no' or B.get('cpu-avx2', [''])[0] != 'yes': print('WRONG  the switch: AVX2 is', A.get('cpu-avx2'), 'and', B.get('cpu-avx2')); bad += 1
for n in [*A, *(k for k in B if k not in A)]:
    if n == 'cpu-avx2': continue
    a, b = A.get(n), B.get(n); note = ''
    if a is None or b is None: s = 'WRONG'; note = 'only with AVX ' + ('off' if b is None else 'on')
    elif n.startswith('crash') or a[0].endswith('BAD') or b[0].endswith('BAD'): s = 'WRONG'; note = 'without AVX as well' if a[0] == b[0] else ''
    elif 'error' in (a[0][:5], b[0][:5]): s = 'none' if a[0][:5] == b[0][:5] else 'WRONG'; note = ' '.join(a) + ' | ' + ' '.join(b)
    elif n.endswith('-play'): s = 'info'; note = f'{a[0]}, {b[0]}'
    elif a[0] == b[0]: s = 'same'
    elif n.startswith('math-') and len(a[0]) == len(b[0]):
        f = lambda s: [struct.unpack('>d', bytes.fromhex(s[i:i+16]))[0] for i in range(0, len(s), 16)]
        m = max(map(ulp, f(a[0]), f(b[0]))); s = 'near' if m <= 1 else 'WRONG'; note = f'at most {m} units in the last place'
    elif len(a) > 2 and len(b) > 2 and len(a[2]) == len(b[2]):
        m = max(abs(x - y) for x, y in zip(bytes.fromhex(a[2]), bytes.fromhex(b[2]))); s = 'near' if m <= 2 else 'WRONG'; note = f'fields differ by at most {m}'
    else: s = 'WRONG'; note = f'{a[0]} {b[0]}'
    bad += s == 'WRONG'; same += s == 'same'; near += s == 'near'; none += s == 'none'
    x, y = (int(v[1]) if v and len(v) > 1 and v[1].isdigit() else 0 for v in (a, b))
    if s in ('same', 'near') and not n.endswith('-play'): t0 += x; t1 += y
    print(f'{s:6} {n:24} {x:7} {y:7} ms  {note}'.rstrip())
p = [d + '/math.bin' for d in sys.argv[1:]]
if any(map(os.path.exists, p)):
    a, b = (array.array('d', open(f, 'rb').read() if os.path.exists(f) else b'') for f in p); m = [ulp(x, y) for x, y in zip(a, b)] or [9]
    print(f'C library: {len(a)} values, {sum(v > 0 for v in m)} differ, at most {max(m)} units in the last place'); bad += max(m) > 1 or len(a) != len(b)
if 'all-done' not in A or 'all-done' not in B: print('WRONG  did not finish'); bad += 1
print(f'{same} the same, {near} nearly, {bad} wrong, {none} could not be tried; {t0/1000:.1f} s without AVX, {t1/1000:.1f} s with'); sys.exit(bad > 0)
