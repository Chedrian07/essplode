// SPDX-License-Identifier: GPL-3.0-only
// 256-bit AVX, AVX2, FMA and F16C for the interpreter. Included by interp.c, after the 128-bit forms.
#pragma once
typedef union {
    Xmm h[2];
    u8 b[32];
    u16 w[16];
    u32 d[8];
    u64 q[4];
    float f[8];
    double lf[4];
} Ymm;
static Ymm yget(CPU *c, int r) { return (Ymm){.h = {c->x[r], c->yh[r]}}; }
static void yput(CPU *c, int r, Ymm v, int l) { c->x[r] = v.h[0], c->yh[r] = l ? v.h[1] : (Xmm){0}; }
static u64 ea_at(CPU *c, const Insn *i, int k) { // k bytes on, wrapping as the address size does
    Insn t = *i;
    t.disp += k;
    return ea(c, &t);
}
static void can_write(CPU *c, u64 a, int n) { // faults as the write would
    xlate(c, a, 1, USER);
    if ((a & 4095) + n > 4096) xlate(c, (a | 4095) + 1, 1, USER);
}
static Ymm ysrc(CPU *c, const Insn *i, int n) { // a whole register, or n bytes of memory
    Ymm v = {0};
    if (!i->mem)
        return yget(c, i->rm);
    mem(c, ea(c, i), &v, n > 16 ? 16 : n, 0, USER);
    if (n > 16) mem(c, ea_at(c, i, 16), v.b + 16, n - 16, 0, USER);
    return v;
}
static u32 fma_nan(int n, const u64 *v, u64 *r) { // the first NaN of multiplicand, multiplier and addend, quieted
    for (int k = 0; k < 3; k++)
        if (n == 4 ? (u32)v[k] << 1 > 0xff000000 : v[k] << 1 > 0xffe0000000000000)
            return *r = v[k] | (n == 4 ? 1ull << 22 : 1ull << 51), 1;
    return 0;
}
static u64 fma1(int n, u64 a, u64 b, u64 s, int neg, int sub) { // (-)a * b +- s, rounded once
    u64 v[3] = {a, b, s}, r, top = n == 4 ? 1ull << 31 : 1ull << 63;
    if (fma_nan(n, v, &r))
        return r;
    a ^= neg ? top : 0, s ^= sub ? top : 0;
    if (n == 4) {
        float x, y, z;
        u32 t = a, u = b, w = s;
        memcpy(&x, &t, 4), memcpy(&y, &u, 4), memcpy(&z, &w, 4);
        __asm__ volatile("fmadd %s0, %s0, %s1, %s2" : "+w"(x) : "w"(y), "w"(z)); // under the guest's rounding
        memcpy(&t, &x, 4);
        return x == x ? t : 0xffc00000;
    }
    double x, y, z;
    memcpy(&x, &a, 8), memcpy(&y, &b, 8), memcpy(&z, &s, 8);
    __asm__ volatile("fmadd %d0, %d0, %d1, %d2" : "+w"(x) : "w"(y), "w"(z));
    memcpy(&r, &x, 8);
    return x == x ? r : 0xfff8000000000000;
}
static u32 half2f(u16 h) {
    u32 s = (u32)(h & 0x8000) << 16, e = h >> 10 & 31, m = h & 1023;
    if (e == 31)
        return s | 0x7f800000 | (m ? 1u << 22 | m << 13 : 0);
    if (!e) {
        if (!m)
            return s;
        for (e = 1; !(m & 1024); e--)
            m <<= 1;
        m &= 1023;
    }
    return s | (e + 112) << 23 | m << 13;
}
static u16 f2half(u32 f, int rc, int daz) { // rc: 0 nearest, 1 down, 2 up, 3 zero
    u32 s = f >> 31, e = f >> 23 & 255, m = f & 0x7fffff, r = s << 15, sh = 13;
    if (e == 255)
        return r | 0x7c00 | (m ? 0x200 | m >> 13 : 0);
    if (!e && daz)
        m = 0;
    if (!e && !m)
        return r;
    m |= e ? 1u << 23 : 0;
    int up = rc == 2 ? !s : rc == 1 ? s : 0; // away from zero
    if (e < 113) // a denormal half
        sh = 126 - (e ? e : 1), sh = sh > 31 ? 31 : sh, e = 0;
    else
        e -= 112, m &= 0x7fffff;
    u32 v = e << 10 | m >> sh, rest = m & ((1u << sh) - 1), mid = 1u << (sh - 1);
    if (e > 30)
        v = 0x7c00;
    else if (rc ? up && rest : rest > mid || (rest == mid && v & 1))
        v++;
    if (v >= 0x7c00)
        v = rc && !up ? 0x7bff : 0x7c00;
    return r | v;
}
static void maskmov(CPU *c, const Insn *i, int l, int n, int store) { // elements that the mask leaves out are not touched and cannot fault
    Ymm m = yget(c, i->sub), v = store ? yget(c, i->reg) : (Ymm){0};
    int len = l ? 32 : 16;
    for (int k = 0; store && k < len; k += n) // a store that faults has written nothing
        if (m.b[k + n - 1] >> 7) can_write(c, ea_at(c, i, k), n);
    for (int k = 0; k < len; k += n)
        if (m.b[k + n - 1] >> 7) mem(c, ea_at(c, i, k), v.b + k, n, store, USER);
    if (!store)
        yput(c, i->reg, v, l);
}
static void gather(CPU *c, const Insn *i, int l, int n) { // what is loaded before a fault stays, and its mask is cleared
    int o = i->opc & 0xff, xn = o & 1 ? 8 : 4, len = l ? 32 : 16, cnt = len / (n > xn ? n : xn), idx = i->index;
    if (i->reg == idx || i->reg == i->sub || idx == i->sub)
        UD;
    Ymm x = yget(c, idx);
    Insn t = *i;
    t.index = -1;
    for (int k = 0; k < cnt; k++) {
        Ymm m = yget(c, i->sub), d = yget(c, i->reg);
        if (m.b[k * n + n - 1] >> 7) {
            u64 at = (xn == 8 ? x.q[k] : (u64)(s32)x.d[k]) << i->scale;
            t.disp = i->disp + (s64)at;
            mem(c, ea(c, &t), d.b + k * n, n, 0, USER);
            c->x[i->reg] = d.h[0], c->yh[i->reg] = d.h[1];
        }
        memset(m.b + k * n, 0, n);
        c->x[i->sub] = m.h[0], c->yh[i->sub] = m.h[1];
    }
    Ymm d = yget(c, i->reg);
    if (cnt * n < 16)
        d.q[1] = 0;
    yput(c, i->reg, d, cnt * n > 16);
    yput(c, i->sub, (Ymm){0}, 0);
}
/* What does not work on each half by itself, and what SSE does not have. 0: neither. */
static int avx_wide(CPU *c, const Insn *i) {
    int op = i->opc, o = op & 0xff, l = i->vex & 1, W = i->vex >> 1, u = i->imm, len = l ? 32 : 16, n;
    Ymm r = {0}, s, v = yget(c, i->sub);
    switch (op) {
    case 0x52c ... 0x52f: maskmov(c, i, l, o & 1 ? 8 : 4, o & 2); return 1;
    case 0x58c: case 0x58e: maskmov(c, i, l, W ? 8 : 4, o & 2); return 1;
    case 0x590 ... 0x593: gather(c, i, l, W ? 8 : 4); return 1;
    case 0x596 ... 0x59f: case 0x5a6 ... 0x5af: case 0x5b6 ... 0x5bf: { // FMA
        int k = o & 15, scalar = k >= 9 && k & 1, form = o >> 4;
        n = W ? 8 : 4;
        Ymm d = yget(c, i->reg);
        s = ysrc(c, i, scalar ? n : len);
        r = d;
        for (int j = 0; j < (scalar ? 1 : len / n); j++) {
            u64 e[3] = {0}; // the destination, VEX.vvvv, the last operand
            memcpy(e, d.b + j * n, n), memcpy(e + 1, v.b + j * n, n), memcpy(e + 2, s.b + j * n, n);
            int sub = k == 6 ? !(j & 1) : k == 7 ? j & 1 : k >> 1 & 1;
            u64 x = form == 9 ? fma1(n, e[0], e[2], e[1], k >= 12, sub) : form == 10 ? fma1(n, e[1], e[0], e[2], k >= 12, sub) : fma1(n, e[1], e[2], e[0], k >= 12, sub);
            memcpy(r.b + j * n, &x, n);
        }
        yput(c, i->reg, r, l && !scalar);
        return 1;
    }
    case 0x513: // VCVTPH2PS
        s = ysrc(c, i, len / 2);
        for (int k = 0; k < len / 4; k++) r.d[k] = half2f(s.w[k]);
        break;
    case 0x91d: // VCVTPS2PH
        s = yget(c, i->reg);
        for (int k = 0; k < len / 4; k++) r.w[k] = f2half(s.d[k], u & 4 ? c->mxcsr >> 13 & 3 : u & 3, c->mxcsr >> 6 & 1);
        if (i->mem) mem(c, ea(c, i), &r, len / 2, 1, USER);
        else yput(c, i->rm, r, 0);
        return 1;
    case 0x545: case 0x546: case 0x547: // VPSRLV, VPSRAVD, VPSLLV
        s = ysrc(c, i, len);
        if (W) for (int k = 0; k < len / 8; k++) r.q[k] = s.q[k] > 63 ? 0 : o == 0x45 ? v.q[k] >> s.q[k] : v.q[k] << s.q[k];
        else for (int k = 0; k < len / 4; k++)
            r.d[k] = o == 0x46 ? (u32)((s32)v.d[k] >> (s.d[k] > 31 ? 31 : s.d[k])) : s.d[k] > 31 ? 0 : o == 0x45 ? v.d[k] >> s.d[k] : v.d[k] << s.d[k];
        break;
    case 0x518: case 0x519: case 0x558: case 0x559: case 0x578: case 0x579: // broadcasts of one element
        n = o == 0x18 || o == 0x58 ? 4 : o == 0x78 ? 1 : o == 0x79 ? 2 : 8;
        s = ysrc(c, i, n);
        for (int k = 0; k < len; k++) r.b[k] = s.b[k % n];
        break;
    case 0x51a: case 0x55a: // VBROADCASTF128, VBROADCASTI128
        s = ysrc(c, i, 16);
        r.h[0] = r.h[1] = s.h[0];
        break;
    case 0x902: // VPBLENDD
        s = ysrc(c, i, len);
        for (int k = 0; k < len / 4; k++) r.d[k] = u >> k & 1 ? s.d[k] : v.d[k];
        break;
    case 0x516: case 0x536: // VPERMPS, VPERMD
        s = ysrc(c, i, 32);
        for (int k = 0; k < 8; k++) r.d[k] = s.d[v.d[k] & 7];
        break;
    case 0x900: case 0x901: // VPERMQ, VPERMPD
        s = ysrc(c, i, 32);
        for (int k = 0; k < 4; k++) r.q[k] = s.q[u >> k * 2 & 3];
        break;
    case 0x906: case 0x946: // VPERM2F128, VPERM2I128
        s = ysrc(c, i, 32);
        for (int k = 0; k < 2; k++)
            if (!(u >> k * 4 & 8)) r.h[k] = (u >> k * 4 & 2 ? s : v).h[u >> k * 4 & 1];
        break;
    case 0x918: case 0x938: // VINSERTF128, VINSERTI128
        s = ysrc(c, i, 16);
        r = v, r.h[u & 1] = s.h[0];
        break;
    case 0x919: case 0x939: // VEXTRACTF128, VEXTRACTI128
        r.h[0] = yget(c, i->reg).h[u & 1];
        if (i->mem) mem(c, ea(c, i), &r, 16, 1, USER);
        else yput(c, i->rm, r, 0);
        return 1;
    default:
        if (!l)
            return 0;
        switch (op) {
        case 0x050: case 0x150: case 0x1d7: // the sign bits of both halves
            n = op == 0x050 ? 4 : op == 0x150 ? 8 : 1;
            s = yget(c, i->rm);
            c->r[i->reg] = 0;
            for (int k = 0; k < 32 / n; k++) c->r[i->reg] |= (u64)(s.b[k * n + n - 1] >> 7) << k;
            return 1;
        case 0x517: case 0x50e: case 0x50f: { // VPTEST, VTESTPS, VTESTPD
            u64 m = op == 0x517 ? ~0ull : o & 1 ? 1ull << 63 : 0x8000000080000000ull, z = 0, cf = 0;
            Ymm d = yget(c, i->reg);
            s = ysrc(c, i, 32);
            for (int k = 0; k < 4; k++) z |= d.q[k] & s.q[k] & m, cf |= ~d.q[k] & s.q[k] & m;
            setf(c, STATUS, (z ? 0 : ZF) | (cf ? 0 : CF));
            return 1;
        }
        case 0x312: s = ysrc(c, i, 32); for (int k = 0; k < 4; k++) r.q[k] = s.q[k & 2]; break; // reads the parts it drops too
        case 0x05a: s = ysrc(c, i, 16); for (int k = 0; k < 4; k++) r.lf[k] = f2d(s.f[k]); break;
        case 0x15a: s = ysrc(c, i, 32); for (int k = 0; k < 4; k++) r.f[k] = d2f(s.lf[k]); l = 0; break;
        case 0x2e6: s = ysrc(c, i, 16); for (int k = 0; k < 4; k++) r.lf[k] = (s32)s.d[k]; break;
        case 0x1e6: case 0x3e6: s = ysrc(c, i, 32); for (int k = 0; k < 4; k++) r.d[k] = cvt32(s.lf[k], op == 0x1e6); l = 0; break;
        case 0x520 ... 0x525: case 0x530 ... 0x535: { // VPMOVSX, VPMOVZX
            int from = 1 << ((o & 7) >= 3) << ((o & 7) == 5), to = (int[]){2, 4, 8, 4, 8, 8}[o & 7];
            s = ysrc(c, i, 32 / to * from);
            for (int k = 0; k < 32 / to; k++) {
                u64 e = 0;
                memcpy(&e, s.b + k * from, from);
                if (!(o & 16)) e = sx(e, from);
                memcpy(r.b + k * to, &e, to);
            }
            break;
        }
        default: return 0;
        }
    }
    yput(c, i->reg, r, l);
    return 1;
}
/* The rest: the 128-bit form on the low halves, then on the high ones. */
static void avx_halves(CPU *c, const Insn *i, u64 *next) {
    int op = i->opc, o = op & 0xff, sc = -1;
    Insn t = *i;
    Xmm x[16], y[16], lo[16];
    t.vex = 0;
    memcpy(x, c->x, 256), memcpy(y, c->yh, 256);
    if (i->mem) {
        u64 a = ea(c, i);
        int store = o == 0x11 || o == 0x29 || o == 0x2b || o == 0x7f || o == 0xe7;
        if (a & 31 && (op == 0x028 || op == 0x128 || op == 0x16f || op == 0x029 || op == 0x129 || op == 0x17f || op == 0x02b || op == 0x12b || op == 0x1e7 || op == 0x52a))
            GP0;
        if (store && op < 0x400)
            can_write(c, a, 16), can_write(c, ea_at(c, i, 16), 16); // a store that faults has written nothing
    }
    if (op == 0x1d1 || op == 0x1d2 || op == 0x1d3 || op == 0x1e1 || op == 0x1e2 || op == 0x1f1 || op == 0x1f2 || op == 0x1f3) { // one count for both, in 16 bytes
        Xmm n;
        srcx(c, i, &n, 16, 0);
        for (sc = 0; sc == i->reg || sc == i->sub; sc++) {}
        c->x[sc] = c->yh[sc] = n;
        t.mem = 0, t.rm = sc;
    }
    Trap *up = c->jmp, tr;
    c->jmp = &tr;
    if (_setjmp(tr.jb)) { // nothing changes on a fault
        memcpy(c->x, x, 256), memcpy(c->yh, y, 256);
        c->jmp = up;
        trap(c, tr.vec, tr.err);
    }
    avx128(c, &t, next);
    memcpy(lo, c->x, 256), memcpy(c->x, c->yh, 256);
    if (t.mem) t.disp += 16;
    if (op == 0x1c6 || op == 0x905 || op == 0x90d) t.imm = (t.imm & 255) >> 2; // these have bits of their own for each half
    if (op == 0x90c) t.imm = (t.imm & 255) >> 4;
    if (op == 0x942) t.imm = (t.imm & 255) >> 3;
    avx128(c, &t, next);
    c->jmp = up;
    memcpy(c->yh, c->x, 256), memcpy(c->x, lo, 256);
    if (sc >= 0) c->x[sc] = x[sc], c->yh[sc] = y[sc];
}
static void avx(CPU *c, const Insn *i, u64 *next) {
    if (avx_wide(c, i))
        return;
    if (i->vex & 1) {
        avx_halves(c, i, next);
        return;
    }
    avx128(c, i, next);
    int d = avx_dst(i);
    if (d >= 0) c->yh[d] = (Xmm){0};
}
