// SPDX-License-Identifier: GPL-3.0-only
// Runs of x87 instructions as ARM64 doubles; included by jit.c. Measurements: docs/DEVELOPMENT.md, "32-bit programs and 3D".
//
// CPU.st keeps the 80-bit registers. With the 53-bit control word 0x27f the values of a run (loads of m32, m64 and integers,
// arithmetic, exchanges, stores, and at its end a comparison) fit doubles exactly, so the run works in v20-v29 and writes the
// registers, tags and status word back once for each part; a store ends a part. A part writes nothing before all of its checks
// passed: after a refused check its instructions and those after it follow one at a time, through the helper, and after a fault
// the guest starts again at the part's first instruction. NZCV is the guest's: only FCOMI at the end of a run may set it.
//
// Checked: the control word; no pending exception; PE already set (it is sticky, so inexact results need no look at FPSR);
// MXCSR, whose rounding and flushing FPCR holds; the tags; and that every value is a zero that is exact or a number well
// inside a double's range, where no result under- or overflows.
enum { XV0 = 20, XVN = 8, XT0 = 28, XT1, XT2 = 16, XVK1, XVK2, XVOK }; // values, temporaries, the range, the checks
typedef struct { u8 full, empty, top; } XSim; // the tags a run needs, and TOP; places are relative to TOP at its start
static _Thread_local struct {
    int plain;             // the instructions after a refused check: x87_op without its own fast paths
    signed char v[8];      // the register of each stack place, -1: only in memory
    u8 dirty, known, tags; // places to write back; places whose tag is known, and the tag
    u8 held;               // registers in use besides those in v
    int first, failed;     // no check yet; out of registers
} xr;

static int x87_kind(const Insn *i) { // 0 not in a run, 1 load or move, 2 arithmetic, 3 store to memory, 4 comparison, 5 flag comparison
    int o = i->opc & 7, g = i->reg & 7, r = i->rm & 7;
    if (i->op != O_X87)
        return 0;
    if (i->mem) {
        if (!(o & 1))
            return g == 2 || g == 3 ? 4 : 2;
        if (o == 1 || o == 5)
            return !g ? 1 : g == 2 || g == 3 ? 3 : 0;
        return !g; // FILD m32, m16
    }
    switch (o) {
    case 0: case 4: return g == 2 || g == 3 ? 4 : 2;
    case 6: return g == 2 ? 0 : g == 3 ? (r == 1) * 4 : 2;
    case 1: return g == 4 && r == 4 ? 4 : g <= 1 || (g == 4 && r <= 1) || (g == 5 && (!r || r == 6));
    case 2: return (g == 5 && r == 1) * 4;
    case 3: case 7: return (g == 5 || g == 6) * 5;
    case 5: return g == 2 || g == 3 ? 1 : (g == 4 || g == 5) * 4;
    }
    return 0;
}
/* The stack after instruction i, 0 if it would over- or underflow or reads a place whose tag is not known. */
static int x87_sim(const Insn *i, XSim *s) {
    int o = i->opc & 7, g = i->reg & 7, r = i->rm & 7, need = 1, push = 0, pop = 0, put = -1;
    if (i->mem) {
        if (o & 1)
            need = g != 0, push = !g, pop = g == 3;
        else
            pop = g == 3;
    } else if (o == 1 && g != 4) {
        if (g == 5)
            need = 0, push = 1;
        else
            need = g ? 1 | 1 << r : 1 << r, push = !g;
    } else if (o == 5 && g < 4)
        put = r, pop = g == 3;
    else if (o == 5 || o == 2 || (!(o & 1) && (g == 2 || g == 3))) // comparisons
        need = 1 | 1 << r, pop = o == 2 || o == 6 ? 2 : o == 5 ? g == 5 : g == 3;
    else if (o == 3 || o == 7)
        need = 1 | 1 << r, pop = o == 7;
    else if (o != 1)
        need = 1 | 1 << r, pop = o == 6;
    for (int k = 0; k < 8; k++)
        if (need >> k & 1) {
            int b = 1 << ((s->top + k) & 7);
            if (!(xr.known & b))
                s->full |= b, xr.known |= b, xr.tags |= b;
            else if (!(xr.tags & b))
                return 0;
        }
    if (put >= 0)
        xr.known |= 1 << ((s->top + put) & 7), xr.tags |= 1 << ((s->top + put) & 7);
    if (push) {
        s->top = (s->top - 1) & 7;
        int b = 1 << s->top;
        if (!(xr.known & b))
            s->empty |= b, xr.known |= b;
        else if (xr.tags & b)
            return 0;
        xr.tags |= b;
    }
    for (; pop; pop--)
        xr.tags &= ~(1 << s->top), s->top = (s->top + 1) & 7;
    return 1;
}
static int x87_alloc(void) {
    int busy = xr.held;
    for (int k = 0; k < 8; k++)
        if (xr.v[k] >= 0)
            busy |= 1 << (xr.v[k] - XV0);
    for (int k = 0; k < XVN; k++)
        if (!(busy >> k & 1))
            return xr.held |= 1 << k, XV0 + k;
    xr.failed = 1;
    return XV0;
}
#define X_FMOVX 0x9e660000u  // general from double
#define X_FCMEQ0 0x5ee0d800u // d == 0
#define X_AND8 0x0e201c00u
#define X_BIC8 0x0e601c00u
#define X_ORR8 0x0ea01c00u
static void x87_check(int m) { // m: all ones if it passed
    v3(xr.first ? X_ORR8 : X_AND8, XVOK, m, xr.first ? m : XVOK);
    xr.first = 0;
}
/* d is in the safe range, or (zero) any zero, or the mask in `also` allows it. */
static void x87_range(int d, int zero, int also) {
    v2(0x5f415400u, XT0, d); // shl #1: without the sign
    if (zero)
        v2(0x5ee09800u, XT1, XT0); // cmeq #0
    v3(0x7ee08400u, XT0, XT0, XVK1); // sub
    v3(0x7ee03400u, XT0, XVK2, XT0); // cmhi
    if (zero)
        v3(X_ORR8, XT0, XT0, XT1);
    if (also >= 0)
        v3(X_ORR8, XT0, XT0, also);
    x87_check(XT0);
}
/* XT0 = whether the single s is a normal number with exponent lo or more; the upper half is garbage. XT2: s without its sign. */
static void x87_range32(int s, int lo) {
    v2(0x0f215400u, XT2, s); // shl v.2s, #1
    e(0x0f006400u | (u32)lo << 5 | XT0); // movi v.2s, #lo, lsl #24
    v3(0x2ea08400u, XT1, XT2, XT0); // sub v.2s
    e(0x0f076400u | (u32)((255 - lo) & 31) << 5 | XT0); // movi v.2s, #(255 - lo), lsl #24
    v3(0x2ea03400u, XT0, XT0, XT1); // cmhi v.2s
}
static void x87_place(int k) { // ADDR = the address of stack place k; T3: TOP at the start
    addsub_i(0, 0, 0, 17, T3, k, 0);
    logic_i(0, 0, 17, 17, bitmask(7, 0));
    x87_st_ptr(ADDR, 17);
}
/* The register with stack place k, which is loaded and checked if need be. T2 collects what is wrong. */
static int x87_val(int k) {
    if (xr.v[k] >= 0)
        return xr.v[k];
    int d = x87_alloc();
    x87_place(k);
    ls_imm(3, 1, 0, 16, ADDR, 0);
    ls_imm(1, 1, 0, 17, ADDR, 8);
    u32 *zero = p;
    cbz(1, 0, 16);
    logic_i(1, 0, T4, 16, bitmask(0x7ff, 1)); // a double holds 53 bits
    logic(1, 1, 0, T2, T2, T4, LSL, 0);
    logic(1, 1, 1, T4, ZR, 16, LSL, 0);
    logic(1, 1, 0, T2, T2, T4, LSR, 63); // not normal
    ubfx(ADDR, 17, 0, 15);
    movi(T4, 16383 - 1023);
    addsub(0, 1, 0, ADDR, ADDR, T4, LSL, 0);
    logic(0, 1, 0, T2, T2, ADDR, LSR, 11); // an exponent a double has not
    addsub_i(0, 1, 0, T4, ADDR, 1, 0);
    logic(0, 1, 0, T2, T2, T4, LSR, 11); // nor may it become 0, which would look like a zero
    ubfx(16, 16, 11, 52);
    logic(1, 1, 0, 16, 16, ADDR, LSL, 52);
    lsri(0, 17, 17, 15);
    logic(1, 1, 0, 16, 16, 17, LSL, 63);
    u32 *end = p;
    e(0x14000000u);
    patch_br(zero, p);
    ubfx(ADDR, 17, 0, 15);
    logic(0, 1, 0, T2, T2, ADDR, LSL, 0); // m = 0 is a zero only with exponent 0
    lsri(0, 17, 17, 15);
    lsli(1, 16, 17, 63);
    patch_br(end, p);
    v2(0x9e670000u, d, 16); // fmov d, x
    x87_range(d, 1, -1);
    xr.v[k] = d;
    return d;
}
static int x87_load(void) { // the memory operand as a double; a denormal single or double, an infinity and a NaN are refused
    int o = I->opc & 7, d = x87_alloc();
    if (o == 0 || o == 1) {
        ea(2), mem_ls(2, 1, 1, d);
        x87_range32(d, 1);
        v2(0x0ea09800u, XT1, XT2); // cmeq v.2s, #0; the upper half is zero, so it passes here
        v3(X_ORR8, XT0, XT0, XT1);
        x87_check(XT0);
        v2(0x1e22c000u, d, d); // fcvt d, s
    } else if (o == 4 || o == 5) {
        ea(3), mem_ls(3, 1, 1, d);
        x87_range(d, 1, -1);
    } else {
        int lg = o == 2 || o == 3 ? 2 : 1;
        ea(lg), mem_ls(lg, 1, 1, d); // not a general register: device memory must not answer here, as a refused run reads again
        if (lg == 1)
            v2(0x0f10a400u, d, d); // sshll v.4s, v.4h, #0
        v2(0x0f20a400u, d, d); // sshll v.2d, v.2s, #0
        v2(0x5e61d800u, d, d); // scvtf d, d
    }
    return d;
}
/* r = a op b by the ModRM number. */
static int x87_arith(int g, int a, int b) {
    int r = x87_alloc();
    if (g == 5 || g == 7) {
        int t = a;
        a = b, b = t;
    }
    v3(g == 0 ? 0x1e602800u : g == 1 ? 0x1e600800u : g < 6 ? 0x1e603800u : 0x1e601800u, r, a, b);
    return r;
}
/* nonzero: the run ends with r, and C1, which an exact zero leaves as it was, depends on the result before. */
static void x87_arith_check(int g, int r, int a, int b, int nonzero) {
    if (g == 5 || g == 7) {
        int t = a;
        a = b, b = t;
    }
    if (nonzero || g == 0 || g == 4 || g == 5) {
        x87_range(r, !nonzero, -1);
        return;
    }
    v2(X_FCMEQ0, XT2, a); // an exact zero, not an underflow
    v2(X_FCMEQ0, XT0, b);
    v3(g == 1 ? X_ORR8 : X_BIC8, XT2, XT2, XT0);
    x87_range(r, 0, XT2);
}
static void x87_arith_c1(int g, int r, int a, int b) { // T2 = 1 if rounding r = a op b made it larger
    if (g == 5 || g == 7) {
        int t = a;
        a = b, b = t;
    }
    if (g == 1)
        e(0x1f608000u | b << 16 | r << 10 | a << 5 | XT0); // fnmsub: a * b - r
    else if (g >= 6)
        e(0x1f408000u | b << 16 | a << 10 | r << 5 | XT0); // fmsub: a - r * b
    else {
        v3(0x1e603800u, XT0, r, a);                         // what b became
        v3(0x1e603800u, XT1, r, XT0);                       // what a became
        v3(0x1e603800u, XT1, a, XT1);
        if (g)
            v3(0x1e602800u, XT0, b, XT0), v3(0x1e603800u, XT0, XT1, XT0);
        else
            v3(0x1e603800u, XT0, b, XT0), v3(0x1e602800u, XT0, XT1, XT0);
    }
    v2(X_FMOVX, 16, XT0);
    movi(T2, 0);
    lsli(1, 17, 16, 1);
    u32 *exact = p;
    cbz(1, 0, 17);
    v2(X_FMOVX, 17, r);
    logic(1, 2, 0, 16, 16, 17, LSL, 0);
    if (g >= 6) {
        v2(X_FMOVX, 17, b);
        logic(1, 2, 0, 16, 16, 17, LSL, 0);
    }
    lsri(1, T2, 16, 63);
    patch_br(exact, p);
}
static void x87_put(int k, int d) { // place k in memory = d, a zero or a normal number
    x87_place(k);
    v2(X_FMOVX, 16, d);
    lsri(1, 17, 16, 48);
    logic_i(0, 0, 17, 17, bitmask(0x8000, 0));
    lsli(1, T4, 16, 1);
    u32 *zero = p;
    cbz(1, 0, T4);
    ubfx(T4, 16, 52, 11);
    logic(0, 1, 0, 17, 17, T4, LSL, 0);
    movi(T4, 16383 - 1023);
    addsub(0, 0, 0, 17, 17, T4, LSL, 0);
    lsli(1, 16, 16, 11);
    logic_i(1, 1, 16, 16, bitmask(1ull << 63, 1));
    u32 *end = p;
    e(0x14000000u);
    patch_br(zero, p);
    movi(16, 0);
    patch_br(end, p);
    ls_imm(3, 0, 0, 16, ADDR, 0);
    ls_imm(1, 0, 0, 17, ADDR, 8);
}
static void x87_set(int k, int d) {
    xr.v[k] = d, xr.dirty |= 1 << k;
}
static void x87_count(int i, int by) { // X87STAT=1
    if (!jit_x87stat)
        return;
    env_ls(3, 1, 16, offsetof(CPU, x87n) + 8 * i);
    addsub_i(1, 0, 0, 16, 16, by, 0);
    env_ls(3, 0, 16, offsetof(CPU, x87n) + 8 * i);
}
#define X87_WORDS(m) (450 + 110 * (m)) // more than a run has besides its instructions one at a time
/* T2 = 1 where C1 stays set: r is a zero, which is exact, and leaves C1 (in T0) as it was. */
static void x87_keep_c1(int r) {
    v2(X_FMOVX, 16, r);
    lsli(1, 16, 16, 1);
    u32 *nz = p;
    cbz(1, 1, 16);
    ubfx(T2, T0, 9, 1);
    patch_br(nz, p);
}
/* Instructions k to k + the result - 1 are done here; 0: none. */
static int x87_run(int k, int n) {
    XSim s = {0};
    int m = 0, work = 0;
    memset(&xr, 0, sizeof xr);
    if (cpu->fcw != 0x27f || cpu->cr0 & 12) // a guess for the time it runs; the run checks
        return 0;
    for (int kind = 0; k + m < n && m < 24 && kind < 4; m++) {
        kind = x87_kind(&insn[k + m]);
        XSim t = s;
        u8 known = xr.known, tags = xr.tags;
        if (!kind || !jitable(&insn[k + m]) || !x87_sim(&insn[k + m], &t)) {
            xr.known = known, xr.tags = tags;
            break;
        }
        s = t, work += kind == 2 || kind >= 4;
    }
    int fnstsw = 0;
    if (m && m < 24 && k + m < n && x87_kind(&insn[k + m - 1]) == 4) {
        const Insn *f = &insn[k + m];
        if (f->op == O_X87 && !f->mem && (f->opc & 7) == 7 && (f->reg & 7) == 4 && !(f->rm & 7) && jitable(f))
            fnstsw = 1;
    }
    int total = m + fnstsw;
    if (!work || code_end - p < (n - k) * 96 + X87_WORDS(total))
        return 0;
    u8 wknown = s.full | s.empty, wtags = s.full; // the tags in memory
    xr.known = xr.tags = 0;
    int nouts0 = nouts, nlate = 0, part = 0, fresh = 1;
    u32 *p0 = p, map0 = t_map, nrel0 = nrel;
    struct { u32 *at; int part; } late[24];
    maps[t_map - 1].cinv |= MAP_NO_PF;

    x87_count(total, 1);
    env_ls(1, 1, T0, offsetof(CPU, fsw)); // on its own: one load of both would wait for the run before to store it
    env_ls(1, 1, 16, offsetof(CPU, fcw));
    logic(0, 1, 0, T2, 16, T0, LSL, 16);
    movi(16, 0x0020027f); // the control word, and in the status word PE without ES and B
    logic(0, 2, 0, T2, T2, 16, LSL, 0);
    movi(17, 0x80a0ffff);
    logic(0, 0, 0, T2, T2, 17, LSL, 0);
    env_ls(2, 1, 16, offsetof(CPU, mxcsr));
    movi(17, 0xe040); // FZ, rounding, DAZ
    logic(0, 0, 0, 16, 16, 17, LSL, 0);
    logic(0, 1, 0, T2, T2, 16, LSL, 0);
    env_ls(2, 1, 16, offsetof(CPU, cr0));
    logic_i(0, 0, 16, 16, bitmask(12, 0));
    logic(0, 1, 0, T2, T2, 16, LSL, 0);
    ubfx(T3, T0, 11, 3);
    env_ls(0, 1, 16, offsetof(CPU, ftw));
    logic(0, 1, 0, 16, 16, 16, LSL, 8);
    shiftv(0, LSR, T1, 16, T3);
    movi(16, wknown);
    logic(0, 0, 0, 16, T1, 16, LSL, 0);
    movi(17, wtags);
    logic(0, 2, 0, 16, 16, 17, LSL, 0);
    logic(0, 1, 0, T2, T2, 16, LSL, 0);
    u32 *early = p;
    cbz(0, 1, T2);
    movi(16, 120ull << 53);
    v2(0x9e670000u, XVK1, 16);
    movi(16, 1926ull << 53); // exponents 120 to 2045
    v2(0x9e670000u, XVK2, 16);

    memset(xr.v, -1, sizeof xr.v);
    xr.first = 1;
    s = (XSim){0};
    /* While a part runs: T0 the status word, T1 the tags and T3 TOP as they were at the start of the run, T2 what is wrong. */
    for (int j = 0; j < m; j++) {
        I = &insn[k + j];
        next_va = iva[k + j] + I->len;
        int o = I->opc & 7, g = I->reg & 7, r = I->rm & 7, kind = x87_kind(I), last = j == m - 1;
        int top = s.top, a = 0, b = 0, d = 0, lg = 0, keep = 0;
        if (fresh && j) {
            maps[t_map++] = (Map){(u32)(p - BCODE(blk)), iva[k + j] & 4095, cinv | MAP_NO_PF};
            movi(T2, 0);
            part = j, xr.first = 1;
        }
        xr.held = 0;
        x87_sim(I, &s);
#define P(i) ((top + (i)) & 7)
        if (kind == 2) {
            a = x87_val(P(0)), b = I->mem ? x87_load() : x87_val(P(r)), d = x87_arith(g, a, b);
            keep = last && fresh;
            x87_arith_check(g, d, a, b, last && !fresh && x87_kind(I - 1) == 2);
            x87_set(I->mem || o == 0 ? P(0) : P(r), d);
        } else if (kind >= 4) {
            a = x87_val(P(0));
            if (o == 1) {
                b = x87_alloc();
                e(0x2f00e400u | b); // movi #0
            } else
                b = I->mem ? x87_load() : x87_val(P(o == 6 || o == 2 ? 1 : r));
        } else if (kind == 3) {
            lg = o == 1 ? 2 : 3;
            a = b = x87_val(P(0));
            if (lg == 2) {
                b = x87_alloc();
                v2(0x1e624000u, b, a); // fcvt s, d
                x87_range32(b, 2);
                v2(X_FCMEQ0, XT1, a);
                v3(X_ORR8, XT0, XT0, XT1);
                v2(0x0e040400u, XT0, XT0); // dup v.2s, v.s[0]
                x87_check(XT0);
            }
        } else if (I->mem)
            x87_set(s.top, x87_load());
        else if (o == 1 && !g)
            x87_set(s.top, x87_val(P(r)));
        else if (o == 1 && g == 1) {
            a = x87_val(P(0)), b = x87_val(P(r));
            x87_set(P(0), b), x87_set(P(r), a);
        } else if (o == 1 && g == 4) {
            a = x87_val(P(0)), d = x87_alloc();
            v2(r ? 0x1e60c000u : 0x1e614000u, d, a); // fabs, fneg
            x87_set(P(0), d);
        } else if (o == 1) {
            d = x87_alloc();
            e((r ? 0x2f00e400u : 0x1e6e1000u) | d); // movi #0, fmov #1.0
            x87_set(s.top, d);
        } else
            x87_set(P(r), x87_val(P(0)));
#undef P
        for (int q = 0; q < 8; q++) // popped
            if (!(xr.dirty >> q & 1) && xr.known >> q & 1 && !(xr.tags >> q & 1))
                xr.v[q] = -1;
        fresh = kind == 3 || last;
        if (!fresh)
            continue;

        if (!xr.first) {
            v2(X_FMOVX, 16, XVOK);
            logic(1, 1, 1, T2, T2, 16, LSL, 0); // or not
        }
        if (jit_x87stat) {
            u32 *ok = p;
            cbz(1, 0, T2);
            x87_count(X87_LATE, 1);
            late[nlate].at = p, late[nlate++].part = part;
            e(0x14000000u);
            patch_br(ok, p);
        } else {
            late[nlate].at = p, late[nlate++].part = part;
            cbz(1, 1, T2);
        }
        if (kind == 3) // the only thing here that can fault
            ea(lg), mem_ls(lg, 0, 1, b);
        int cc = 0; // T2 = new condition codes
        if (kind == 2) {
            x87_arith_c1(g, d, a, b);
            if (keep)
                x87_keep_c1(d);
            lsli(0, T2, T2, 9), cc = 1;
        } else if (kind == 4) {
            v3(0x7ee0e400u, XT0, b, a); // fcmgt: C0
            v3(0x5e60e400u, XT1, a, b); // fcmeq: C3
            v2(X_FMOVX, 16, XT0);
            v2(X_FMOVX, 17, XT1);
            logic_i(0, 0, 16, 16, bitmask(0x100, 0));
            logic_i(0, 0, 17, 17, bitmask(0x4000, 0));
            logic(0, 1, 0, T2, 16, 17, LSL, 0), cc = 1;
        } else if (lg == 2) {
            v2(0x1e22c000u, XT0, b); // fcvt d, s
            v2(X_FMOVX, 16, XT0);
            v2(X_FMOVX, 17, a);
            lsli(1, 16, 16, 1);
            lsli(1, 17, 17, 1);
            addsub(1, 1, 0, 17, 17, 16, LSL, 0);
            lsri(1, T2, 17, 63);
            lsli(0, T2, T2, 9), cc = 1;
        }
        for (int q = 0; q < 8; q++)
            if (xr.dirty >> q & 1)
                x87_put(q, xr.v[q]);
        xr.dirty = 0;
        if (((xr.tags ^ wtags) & xr.known) | (xr.known & ~wknown)) {
            movi(16, xr.known);
            logic(0, 0, 1, 17, T1, 16, LSL, 0);
            logic_i(0, 0, 17, 17, bitmask(255, 0));
            movi(16, xr.tags & xr.known);
            logic(0, 1, 0, 17, 17, 16, LSL, 0);
            logic(0, 1, 0, 17, 17, 17, LSL, 8);
            shiftv(0, LSL, 17, 17, T3);
            lsri(0, 17, 17, 8);
            env_ls(0, 0, 17, offsetof(CPU, ftw));
            wtags = (wtags & ~xr.known) | (xr.tags & xr.known), wknown |= xr.known;
        }
        if (kind == 4) {
            movi(16, 0x4700);
            logic(0, 0, 1, T0, T0, 16, LSL, 0);
        } else
            logic_i(0, 0, T0, T0, bitmask(~0x200u, 0));
        addsub_i(0, 0, 0, 17, T3, s.top, 0);
        bfi(T0, 17, 11, 3);
        if (cc)
            logic(0, 1, 0, T0, T0, T2, LSL, 0);
        env_ls(1, 0, T0, offsetof(CPU, fsw));
        guest_va(1, 16, next_va - I->len);
        env_ls(3, 0, 16, offsetof(CPU, fip));
        env_ls(3, 0, I->mem ? ea_reg() : ZR, offsetof(CPU, fdp));
        if (last && fnstsw)
            bfi(RAX, T0, 0, 16);
        if (kind == 5) {
            e(N_FCMPD | b << 16 | a << 5);
            movi(RPF, 1);
            movr(0, RAF, RPF);
            e(N_AXFLAG);
        }
        for (int q = 0; q < 8; q++)
            if (xr.known >> q & 1 && !(xr.tags >> q & 1))
                xr.v[q] = -1;
    }
    if (xr.failed) { // more values than registers
        p = p0, t_map = map0, nrel = nrel0, nouts = nouts0;
        maps[t_map - 1].cinv &= ~MAP_NO_PF;
        I = &insn[k], next_va = iva[k] + I->len;
        return 0;
    }
    u32 *done = p;
    e(0x14000000u);
#ifdef CHECK_JIT
    if (p - p0 > X87_WORDS(total))
        printf("x87 run of %d: %d words\n", total, (int)(p - p0)), abort();
#endif
    patch_br(early, p);
    x87_count(X87_REFUSED, 1);
    xr.plain = 1;
    for (int j = 0, q = 0; j < total; j++) {
        I = &insn[k + j];
        next_va = iva[k + j] + I->len;
        interp_out = 0;
        maps[t_map++] = (Map){(u32)(p - BCODE(blk)), iva[k + j] & 4095, cinv};
        for (; q < nlate && late[q].part == j; q++)
            patch_br(late[q].at, p);
        x87_op();
    }
    xr.plain = 0;
    patch_br(done, p);
    return total;
}
