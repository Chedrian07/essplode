# SPDX-License-Identifier: GPL-3.0-only
# REFERENCE OURS: the two serial logs of d3d9.exe; compares the pictures as d3d.c does
import sys, re
W = 256
def read(name):
    b = open(name, 'rb').read(); pics = {}; done = {}
    for m in re.finditer(rb'@@(done|skip|BAD ) (\w+): tolerance (\d+), (\d+) us', b): done[m[2].decode()] = (m[1].decode(), int(m[3]), int(m[4]))
    for m in re.finditer(rb'@@PIC (\w+)-h (\d+)\r\n', b): pics[m[1].decode()] = b[m.end():m.end() + int(m[2])]
    return done, pics
def far(a, i, b, j, t): return any(abs(a[i + k] - b[j + k]) > t for k in range(4))
(da, pa), (db, pb) = read(sys.argv[1]), read(sys.argv[2])
good = 0
for n, (st, t, us) in db.items():
    a, b = pa.get(n), pb.get(n)
    if n in ('lock_target', 'backbuffer') and a and b: a, b = (bytes(x if k % 4 < 3 else 0 for k, x in enumerate(v)) for v in (a, b)) # from a format without alpha: it may be anything
    if st != 'done' or not a or not b or len(a) != len(b):
        print('BAD ' if st != 'skip' else 'skip', n, 'ours:', st, 'reference:', da.get(n, ('missing',))[0]); continue
    diff = wrong = most = 0; at = None
    if a != b:
        for p in range(W * W):
            if a[p * 4:p * 4 + 4] == b[p * 4:p * 4 + 4]: continue
            most = max(most, max(abs(a[p * 4 + k] - b[p * 4 + k]) for k in range(4)))
            if not far(a, p * 4, b, p * 4, t): continue
            diff += 1; x, y = p % W, p // W
            if all(far(a, (v * W + u) * 4, b, p * 4, t) for v in range(max(y - 1, 0), min(y + 2, W)) for u in range(max(x - 1, 0), min(x + 2, W))):
                wrong += 1; at = at or (x, y, a[p * 4:p * 4 + 4].hex(), b[p * 4:p * 4 + 4].hex())
    drawn = sum(a[p * 4:p * 4 + 4] != b'\x4d\x33\x1a\xff' for p in range(W * W))
    ok = wrong <= {"msaa": 40, "ps_texgrad": 600}.get(n, 8) and diff <= (W * W // 100 if n in ("sprites", "ps_texgrad") else W * W // 8 if n == "rt_readback" else W * W // 200) and drawn > 500; good += ok
    print('ok  ' if ok else 'BAD ', n, f'{drawn} drawn, {diff - wrong} on an edge, {wrong} wrong {at or ""} by {most} at most; {da[n][2]} us, ours {us} us')
print(good, 'of', len(db), 'agree')
