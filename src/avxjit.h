// SPDX-License-Identifier: GPL-3.0-only
// Translates AVX, AVX2 and FMA. Included by jit.c, after the SSE translation, which it uses for each 128-bit half.
#pragma once
/* The low halves are ARM's v0-v15, as in SSE code. The high halves are only in memory (CPU.yh), and loaded to work on.
 * What faults must do so before a register changes: operands in memory are loaded first. */
#define N_FMLA4S 0x4e20cc00u
#define N_FMLA2D 0x4e60cc00u
#define N_FMLS (1u << 23) // added to FMLA
#define N_FNEG4S 0x6ea0f800u
#define N_FNEG2D 0x6ee0f800u
static _Thread_local int avx_checked; // this block has looked at avx_slow
static _Thread_local u32 yzero;       // high halves that this block has set to zero
_Static_assert(offsetof(CPU, yh) % 16 == 0 && offsetof(CPU, yh) + 256 <= 65536, "yh is out of reach");
static void yload(int r, int t) {
    if (yzero >> r & 1)
        v2(N_MOVI0, t, 0);
    else
        ls_imm(4, 1, 1, t, SPR, offsetof(CPU, yh) + r * 16);
}
static void ystore(int r, int t) {
    ls_imm(4, 0, 1, t, SPR, offsetof(CPU, yh) + r * 16);
    yzero &= ~(1u << r);
}
static void yclear(int r) {
    if (yzero >> r & 1)
        return;
    v2(N_MOVI0, VT0, 0);
    ls_imm(4, 0, 1, VT0, SPR, offsetof(CPU, yh) + r * 16);
    yzero |= 1u << r;
}
enum { AVX_NO, AVX_BINARY, AVX_UNARY, AVX_LOAD, AVX_STORE, AVX_MERGE, AVX_PLAIN, AVX_OWN, AVX_FMA };
static int avx_kind(const Insn *i) {
    int op = i->opc, l = i->vex & 1, v = i->ssz;
    if (op < 0x400 && simple_ix[op])
        return AVX_BINARY;
    switch (op) {
    case 0x0c6: case 0x1c6: case 0x163: case 0x167: case 0x16b: case 0x1f4: case 0x1e4: case 0x1e5: case 0x1f5: case 0x1f6:
    case 0x500 ... 0x50b: case 0x528: case 0x529: case 0x52b: case 0x537 ... 0x540: case 0x902: case 0x90c ... 0x90f:
    case 0x17c: case 0x17d: case 0x37c: case 0x37d: case 0x1d0: case 0x3d0: case 0x5dc ... 0x5df: case 0x944:
    case 0x0c2: case 0x1c2: return AVX_BINARY;
    case 0x170: case 0x270: case 0x370: case 0x051: case 0x151: case 0x052: case 0x053: case 0x05b: case 0x15b: case 0x25b:
    case 0x51c ... 0x51e: case 0x212: case 0x216: case 0x908: case 0x909: case 0x904: case 0x905: return AVX_UNARY;
    case 0x312: return l ? AVX_UNARY : AVX_PLAIN;
    case 0x010: case 0x110: case 0x028: case 0x128: case 0x16f: case 0x26f: case 0x3f0: case 0x52a: return AVX_LOAD;
    case 0x011: case 0x111: case 0x029: case 0x129: case 0x17f: case 0x27f: case 0x1e7: case 0x02b: case 0x12b: return AVX_STORE;
    case 0x210: case 0x310: case 0x211: case 0x311: return v ? AVX_MERGE : AVX_PLAIN;
    case 0x2c2: case 0x3c2: return i->imm & 8 ? AVX_OWN : AVX_MERGE;
    case 0x22a: case 0x32a: case 0x251: case 0x351: case 0x252: case 0x253: case 0x258 ... 0x25a: case 0x25c ... 0x25f:
    case 0x358 ... 0x35a: case 0x35c ... 0x35f: case 0x90a: case 0x90b: case 0x012: case 0x016: case 0x112: case 0x116:
    case 0x1c4: case 0x920 ... 0x922: return AVX_MERGE;
    case 0x22c: case 0x22d: case 0x32c: case 0x32d: case 0x02e: case 0x02f: case 0x12e: case 0x12f: case 0x16e: case 0x17e:
    case 0x27e: case 0x1d6: case 0x013: case 0x017: case 0x113: case 0x117: case 0x1c5: case 0x914 ... 0x917: case 0x541:
    case 0x5db: case 0x9df: return AVX_PLAIN;
    case 0x05a: case 0x15a: case 0x1e6: case 0x2e6: case 0x3e6: return l ? AVX_OWN : AVX_PLAIN;
    case 0x517: case 0x520 ... 0x525: case 0x530 ... 0x535: case 0x050: case 0x150: case 0x1d7: return l ? AVX_OWN : AVX_PLAIN;
    case 0x077: case 0x0ae: case 0x171 ... 0x173: case 0x1d1 ... 0x1d3: case 0x1e1: case 0x1e2: case 0x1f1 ... 0x1f3:
    case 0x518: case 0x519: case 0x558: case 0x559: case 0x578: case 0x579: case 0x51a: case 0x55a:
    case 0x900: case 0x901: case 0x906: case 0x946: case 0x918: case 0x938: case 0x919: case 0x939: case 0x516: case 0x536:
    case 0x94a ... 0x94c: return AVX_OWN;
    case 0x50c ... 0x50f: case 0x545 ... 0x547: case 0x590 ... 0x593: return AVX_OWN;
    case 0x596 ... 0x59f: case 0x5a6 ... 0x5af: case 0x5b6 ... 0x5bf: return AVX_FMA;
    }
    return AVX_NO;
}
static int avx_ok(const Insn *i) {
    if (no_afp)
        return 0;
    if (i->opc >= 0x590 && i->opc <= 0x593 && (i->seg || i->reg == i->index || i->reg == i->sub || i->index == i->sub)) // #UD
        return 0;
    return interp_avx && tmode == 8 && (!i->mem || i->asz == 8) && avx_kind(i);
}
static void half(int op, int reg, int rm, int imm) { // the SSE form of op on two registers
    const Insn *was = I;
    Insn c = *I;
    c.op = O_SSE, c.opc = op, c.mem = 0, c.reg = reg, c.rm = rm, c.imm = imm;
    I = &c, sse(), I = was;
}
static void half_unary(int op, int reg, int rm, int imm) {
    if (op == 0x904)
        shuf4(VT1, rm, rm, imm), vmov(reg, VT1);
    else if (op == 0x905) {
        ins(3, VT1, 0, rm, imm & 1);
        ins(3, VT1, 1, rm, imm >> 1 & 1);
        vmov(reg, VT1);
    } else
        half(op, reg, rm, imm);
}
static int ysrc(int l) { // the last operand's low half; one in memory is loaded, with its high half to YH
    if (!I->mem)
        return I->rm;
    int a = ea_reg();
    ls_imm(4, 1, 1, YL, a, 0);
    if (l)
        ls_imm(4, 1, 1, YH, a, 16);
    return YL;
}
static int shuffled(int op, int imm) { // the immediate for the high half
    return op == 0x1c6 || op == 0x905 || op == 0x90d ? imm >> 2 : op == 0x90c ? imm >> 4 : imm;
}
static void avx_cmp(int d, int a, int b, int k, int dbl) { // predicates 8 to 15; d is neither a nor b
    u32 gt = dbl ? N_FCMGT2D : N_FCMGT4S, ge = dbl ? N_FCMGE2D : N_FCMGE4S;
    k &= 7;
    if (k == 0 || k == 4) { // equal or unordered, and its opposite
        v3(gt, d, a, b);
        v3(gt, VT2, b, a);
        v3(N_ORR16B, d, d, VT2);
    } else if (k == 3 || k == 7) // never, always
        v2(N_MOVI0, d, 0);
    else
        v3(k == 1 || k == 5 ? ge : gt, d, a, b);
    if (k <= 2 || k == 7)
        v2(N_NOT16B, d, d);
}
static void avx_binary(int op, int l) {
    int d = I->reg, v = I->sub, imm = I->imm & 255, ix = op < 0x400 ? simple_ix[op] : 0;
    if (op == 0x902)
        op = 0x90c; // the same blend
    if ((op == 0x1ef || op == 0x057 || op == 0x157 || (op >= 0x1f8 && op <= 0x1fb)) && !I->mem && I->rm == v) {
        v2(N_MOVI0, d, 0);
        yclear(d);
        return;
    }
    int s = ysrc(l);
    if (l && !I->mem) // before the destination changes, though its high half is only in memory
        yload(I->rm, YH);
    if (l)
        yload(v, YD);
    if (ix) {
        u32 n = simple[ix - 1].op;
        int sw = simple[ix - 1].swap;
        v3(n, d, sw ? s : v, sw ? v : s);
        if (l)
            v3(n, YD, sw ? YH : YD, sw ? YD : YH);
    } else if ((op == 0x0c2 || op == 0x1c2) && imm & 8) {
        avx_cmp(VT1, v, s, imm, op == 0x1c2);
        vmov(d, VT1);
        if (l) avx_cmp(VT1, YD, YH, imm, op == 0x1c2), vmov(YD, VT1);
    } else {
        int t = s == d && v != d ? YE : d;
        vmov(t, v);
        half(op, t, s, imm);
        vmov(d, t);
        if (l)
            half(op, YD, YH, shuffled(op, imm));
    }
    if (l) ystore(d, YD);
    else yclear(d);
}
static void avx_unary(int op, int l) {
    int d = I->reg, imm = I->imm & 255, s = ysrc(l);
    if (l && !I->mem)
        yload(I->rm, YH);
    half_unary(op, d, s, imm);
    if (l) half_unary(op, YD, YH, shuffled(op, imm)), ystore(d, YD);
    else yclear(d);
}
static void avx_move(int op, int l, int store) {
    int from = store ? I->reg : I->rm, to = store ? I->rm : I->reg;
    if (!I->mem) {
        if (l) yload(from, YD);
        vmov(to, from);
        if (l) ystore(to, YD);
        else yclear(to);
        return;
    }
    int a = ea_reg(), o = op & 0xff, aligned = o == 0x28 || o == 0x29 || o == 0x2a || o == 0x2b || o == 0xe7 || op == 0x16f || op == 0x17f;
    if (aligned) {
        ubfx(T0, a, 0, 4 + l);
        slow_if(0, 1, T0);
    } else if (l && store) { // across a page, both must be writable first
        addsub_i(1, 0, 0, T0, a, 31, 0);
        logic(1, 2, 0, T0, T0, a, LSL, 0);
        ubfx(T0, T0, 12, 1);
        u32 *skip = p;
        cbz(0, 0, T0);
        lse(0, 3, ZR, ZR, a); // an atomic OR of zero faults as the store would and changes nothing
        addsub_i(1, 0, 0, T0, a, 31, 0);
        logic_i(1, 0, T0, T0, bitmask(~4095ull, 1));
        lse(0, 3, ZR, ZR, T0);
        patch_br(skip, p);
    }
    if (store) {
        ls_imm(4, 0, 1, from, a, 0);
        if (l) yload(from, YD), ls_imm(4, 0, 1, YD, a, 16);
        return;
    }
    if (l) {
        ls_imm(4, 1, 1, YL, a, 0); // in this order, for the fault's address; nothing has changed if the second one faults
        ls_imm(4, 1, 1, YH, a, 16);
        vmov(to, YL);
        ystore(to, YH);
    } else {
        ls_imm(4, 1, 1, to, a, 0);
        yclear(to);
    }
}
static void avx_plain(int op, int merge) { // the SSE form as it is, on VEX.vvvv's copy if there is one
    Insn c = *I;
    const Insn *was = I;
    int d = I->reg, store = op == 0x211 || op == 0x311;
    c.op = O_SSE;
    if (merge) {
        int gpr = op == 0x22a || op == 0x32a || op == 0x1c4 || op == 0x920 || op == 0x922;
        if (store) // VMOVSS and VMOVSD between registers: the same as the other form with the operands exchanged
            c.opc = op - 1, c.reg = d = was->rm, c.rm = was->reg;
        if (c.mem && !gpr) { // nothing changes before a fault
            int lg = op == 0x112 || op == 0x116 || op == 0x012 || op == 0x016 || op >> 8 == 3 || op == 0x90b ? 3 : 2;
            ea(lg);
            mem_ls(lg, 1, 1, YL);
            if (op == 0x012) c.opc = 0x112; // from memory; the register form takes the other half
            if ((c.opc & 0xff) == 0x12 || (c.opc & 0xff) == 0x16) {
                vmov(d, I->sub);
                ins(3, d, (op & 0xff) == 0x16, YL, 0);
                yclear(d);
                return;
            }
            c.mem = 0, c.rm = YL;
            if (op == 0x921) c.imm &= 63; // the element from memory
        } else if (c.mem) { // to a general register first
            int n = op == 0x1c4 ? 1 : op == 0x920 ? 0 : (I->vex >> 1) + 2;
            ea(n);
            mem_ls(n, 1, 0, T4);
            c.mem = 0, c.rm = T4;
        } else if (!gpr && c.rm == d && I->sub != d)
            vmov(YL, c.rm), c.rm = YL;
        vmov(d, I->sub);
        c.reg = d;
    }
    I = &c, sse(), I = was;
    if (!merge)
        d = avx_dst(I);
    if (d >= 0)
        yclear(d);
}
static void dup(int lg, int d, int s) { e(0x4e000400u | 1u << lg << 16 | s << 5 | d); }
static void avx_fma(int op, int l) {
    int k = op & 15, form = op >> 4 & 15, w = I->vex >> 1, alt = k < 8, scalar = !alt && k & 1, d = I->reg, v = I->sub, s;
    if (scalar) {
        l = 0;
        s = I->rm;
        if (I->mem) ea(2 + w), mem_ls(2 + w, 1, 1, YL), s = YL;
    } else
        s = ysrc(l);
    for (int h = 0; h <= l; h++) {
        int D = d, V = v, S = s;
        if (h) {
            yload(d, YD), yload(v, YE), D = YD, V = YE;
            if (!I->mem) yload(I->rm, YH);
            S = YH;
        }
        int a = form == 9 ? D : V, b = form == 10 ? D : S, c = form == 9 ? V : form == 10 ? S : D;
        u32 eq = w ? N_FCMEQ2D : N_FCMEQ4S;
        if (alt || k >= 14 || k == 10 || k == 11) { // minus the addend, unless it is a NaN, which keeps its sign
            v3(eq, VT0, c, c);
            if (alt) { // FMADDSUB: only in the even elements; FMSUBADD: only in the odd ones
                e((w ? 0x2f07e7e0u : 0x6f00e5e0u) | VT1); // movi: ones in element 0, or in 0 and 2
                v3(k == 6 ? N_AND16B : N_BIC16B, VT0, VT0, VT1);
            }
            v2(w ? N_FNEG2D : N_FNEG4S, VT1, c);
            v3(N_BSL16B, VT0, VT1, c);
        } else
            vmov(VT0, c);
        v3((w ? N_FMLA2D : N_FMLA4S) + (k >= 12 ? N_FMLS : 0), VT0, a, b);
        v3(eq, VT1, a, a); // ARM takes the addend's NaN first, x86 the factors'
        v3(eq, VT2, b, b);
        v3(N_AND16B, VT1, VT1, VT2);
        v3(w ? N_FADD2D : N_FADD4S, VT2, a, b);
        v3(N_BSL16B, VT1, VT0, VT2);
        if (h) ystore(d, VT1);
        else if (scalar) ins(2 + w, d, 0, VT1, 0);
        else vmov(d, VT1);
    }
    if (!l) yclear(d);
}
static void dup_x(int lg, int d, u64 k) { // the number in every element of 4 or 8 bytes
    movi(T0, k);
    e((lg == 3 ? 0x4e080c00u : 0x4e040c00u) | T0 << 5 | d);
}
static void avx_test(int s, int l, u64 bits) { // VPTEST; VTESTPS and VTESTPD, which look at these bits of each 8 bytes
    if (l) yload(I->reg, YD);
    if (l && !I->mem) yload(I->rm, YH);
    if (~bits) dup_x(3, VT0, bits);
    for (int j = 0; j < 2; j++) {
        u32 n = j ? N_BIC16B : N_AND16B;
        v3(n, VT1, s, I->reg);
        if (l) v3(n, VT2, YH, YD), v3(N_ORR16B, VT1, VT1, VT2);
        if (~bits) v3(N_AND16B, VT1, VT1, VT0);
        umov(3, T0, VT1, 0);
        umov(3, T1, VT1, 1);
        logic(1, 1, 0, T0, T0, T1, LSL, 0);
        logic(1, 3, 0, ZR, T0, T0, LSL, 0);
        cset(T2 + j, EQ);
    }
    rmif(T2, 62, 13);
    rmif(T3, 63, 2);
    cinv = 0;
    clear_pa();
}
/* Gathers load everything before a register changes, so one that faults has not completed its first elements, as the interpreter
 * and a processor do; the instruction starts again anyway. With elements masked out, the interpreter runs it. */
static void gather(int op, int l) {
    int o = op & 1, w = I->vex >> 1, lg = 2 + w, d = I->reg, m = I->sub, cnt = (l ? 32 : 16) >> (o || w ? 3 : 2), size = cnt << lg;
    umov(3, T0, m, 0);
    if (size > 8) umov(3, T1, m, 1), logic(1, 0, 0, T0, T0, T1, LSL, 0);
    if (size > 16) {
        yload(m, YE);
        for (int k = 0; k < 2; k++) umov(3, T1, YE, k), logic(1, 0, 0, T0, T0, T1, LSL, 0);
    }
    if (!w) logic(1, 0, 0, T0, T0, T0, LSL, 32);
    lsri(1, T0, T0, 63);
    slow_if(0, 0, T0);
    if (I->base < 0) movi(ADDR, I->disp);
    else addi(1, ADDR, I->base, I->disp);
    if (cnt << (2 + o) > 16) yload(I->index, YH);
    if (size == 8) v2(N_MOVI0, VT1, 0);
    for (int k = 0; k < cnt; k++) {
        int per = o ? 2 : 4, x = k < per ? I->index : YH, to = k << lg < 16 ? VT1 : YD, at = k & ((16 >> lg) - 1);
        if (o) umov(3, T0, x, k % per);
        else e(0x4e002c00u | (u32)(k % per << 3 | 4) << 16 | x << 5 | T0); // smov
        addsub(1, 0, 0, T0, ADDR, T0, LSL, I->scale);
        e((w ? 0x0d408400u | (u32)at << 30 : 0x0d408000u | (u32)(at >> 1) << 30 | (at & 1) << 12) | T0 << 5 | to); // ld1 of one element
    }
    vmov(d, VT1);
    if (size > 16) ystore(d, YD);
    else yclear(d);
    v2(N_MOVI0, m, 0);
    yclear(m);
}
static void shift_each(int op, int w, int d, int v, int n) { // VPSRLV, VPSRAVD, VPSLLV: v by the counts in n
    u32 sz = w ? 1u << 22 : 0;
    if (op == 0x546) {
        dup_x(2, VT0, 31);
        v3(0x6ea06c00u, VT1, n, VT0); // umin: copies of the sign
    } else {
        dup_x(2 + w, VT0, 32 << w);
        v3(0x6ea03400u | sz, VT2, VT0, n); // cmhi: a count of the width or more leaves nothing
        vmov(VT1, n);
    }
    if (op != 0x547) v2(0x6ea0b800u | sz, VT1, VT1); // neg: to the right
    v3((op == 0x546 ? 0x4ea04400u : 0x6ea04400u) | sz, d, v, VT1); // sshl, ushl
    if (op != 0x546) v3(N_AND16B, d, d, VT2);
}
static void permil(int dbl, int d, int v, int n) { // VPERMILPS, VPERMILPD: elements of v by the numbers in n
    if (dbl) {
        dup_x(3, VT0, 2);
        v3(0x4ee08c00u, VT1, n, VT0); // cmtst
        e(0x4e180400u | v << 5 | VT2); // dup v.2d[1]
        e(0x4e080400u | v << 5 | VT0); // dup v.2d[0]
        v3(N_BSL16B, VT1, VT2, VT0);
        vmov(d, VT1);
        return;
    }
    dup_x(2, VT0, 3);
    v3(N_AND16B, VT1, n, VT0);
    dup_x(2, VT0, 0x04040404);
    v3(N_MUL4S, VT1, VT1, VT0);
    dup_x(2, VT0, 0x03020100);
    v3(N_ORR16B, VT1, VT1, VT0);
    v3(N_TBL, d, v, VT1);
}
static void avx_own(int op, int l) {
    int d = I->reg, v = I->sub, imm = I->imm & 255, s, o = op & 0xff;
    switch (op) {
    case 0x077: // VZEROUPPER, VZEROALL
        if (I->imm)
            for (int k = 0; k < 16; k++) v2(N_MOVI0, k, 0);
        if (yzero != 0xffff) {
            v2(N_MOVI0, VT0, 0);
            int at = offsetof(CPU, yh);
            addsub_i(1, 0, 0, T0, SPR, at & 4095, 0);
            if (at >> 12) addsub_i(1, 0, 0, T0, T0, at >> 12, 1);
            for (int k = 0; k < 16; k += 2)
                if ((yzero >> k & 3) != 3)
                    e(0xad000000u | (u32)k << 15 | VT0 << 10 | T0 << 5 | VT0); // stp q16, q16, [x19, #k * 16]
            yzero = 0xffff;
        }
        return;
    case 0x0ae: mxcsr_op(); return;
    case 0x1d7: // the sign bits of 32 bytes
        yload(I->rm, YH);
        v2(N_CMLT016B, VT0, I->rm);
        v2(N_CMLT016B, VT1, YH);
        v3(N_AND16B, VT0, VT0, VKB);
        v3(N_AND16B, VT1, VT1, VKB);
        v3(N_ADDP16B, VT0, VT0, VT1);
        v3(N_ADDP16B, VT0, VT0, VT0);
        v3(N_ADDP16B, VT0, VT0, VT0);
        v2(N_FMOVWS, d, VT0);
        return;
    case 0x050: case 0x150:
        yload(I->rm, YH);
        half(op, T3, I->rm, 0);
        half(op, T4, YH, 0);
        logic(0, 1, 0, d, T3, T4, LSL, op == 0x050 ? 4 : 2);
        return;
    case 0x517: avx_test(ysrc(1), 1, ~0ull); return;
    case 0x50e: avx_test(ysrc(l), l, 0x8000000080000000ull); return;
    case 0x50f: avx_test(ysrc(l), l, 1ull << 63); return;
    case 0x590 ... 0x593: gather(op, l); return;
    case 0x171 ... 0x173: { // by an immediate: VEX.vvvv is the destination and ModRM.reg says which shift
        if (l) yload(I->rm, YD);
        vmov(v, I->rm);
        half(op, I->reg, v, imm);
        if (l) half(op, I->reg, YD, imm), ystore(v, YD);
        else yclear(v);
        return;
    }
    case 0x1d1 ... 0x1d3: case 0x1e1: case 0x1e2: case 0x1f1 ... 0x1f3: // by one count for all
        s = ysrc(0);
        if (s == d) vmov(YL, s), s = YL;
        if (l) yload(v, YD);
        vmov(d, v);
        shift_by(d, s, o);
        if (l) shift_by(YD, s, o), ystore(d, YD);
        else yclear(d);
        return;
    case 0x518: case 0x519: case 0x558: case 0x559: case 0x578: case 0x579: {
        int lg = o == 0x78 ? 0 : o == 0x79 ? 1 : o & 1 ? 3 : 2;
        s = I->rm;
        if (I->mem) ea(lg), mem_ls(lg, 1, 1, YL), s = YL;
        dup(lg, d, s);
        if (l) ystore(d, d);
        else yclear(d);
        return;
    }
    case 0x51a: case 0x55a:
        s = ysrc(0);
        vmov(d, s);
        ystore(d, d);
        return;
    case 0x900: case 0x901:
        s = ysrc(1);
        if (!I->mem) yload(I->rm, YH);
        for (int k = 0; k < 4; k++) {
            int from = imm >> k * 2 & 3;
            ins(3, k < 2 ? VT0 : YD, k & 1, from & 2 ? YH : s, from & 1);
        }
        vmov(d, VT0);
        ystore(d, YD);
        return;
    case 0x906: case 0x946: { // each half is one of four, or zero
        s = ysrc(1);
        if (!I->mem) yload(I->rm, YH);
        int t[2] = {VT1, YD};
        for (int k = 0; k < 2; k++) {
            int from = imm >> k * 4 & 15;
            if (from & 8) v2(N_MOVI0, t[k], 0);
            else if ((from & 3) == 1) yload(v, t[k]);
            else vmov(t[k], (from & 3) == 0 ? v : (from & 3) == 2 ? s : YH);
        }
        vmov(d, VT1);
        ystore(d, YD);
        return;
    }
    case 0x918: case 0x938:
        s = ysrc(0);
        if (imm & 1) {
            vmov(YD, s);
            vmov(d, v);
        } else {
            yload(v, YD);
            vmov(d, s);
        }
        ystore(d, YD);
        return;
    case 0x919: case 0x939:
        s = d;
        if (imm & 1) yload(d, YD), s = YD;
        if (I->mem) {
            ea(4);
            mem_ls(4, 0, 1, s);
        } else {
            vmov(I->rm, s);
            yclear(I->rm);
        }
        return;
    case 0x516: case 0x536: // a table look-up of 32 bytes: element n is bytes 4n to 4n + 3
        s = ysrc(1);
        if (!I->mem) vmov(YL, s), yload(I->rm, YH);
        yload(v, YD);
        movi(T0, 7);
        e(0x4e040c00u | T0 << 5 | VT0); // dup v.4s
        movi(T0, 0x04040404);
        e(0x4e040c00u | T0 << 5 | VT1);
        movi(T0, 0x03020100);
        e(0x4e040c00u | T0 << 5 | VT2);
        for (int h = 0; h < 2; h++) {
            int t = h ? YD : VT3;
            v3(N_AND16B, t, h ? YD : v, VT0);
            v3(N_MUL4S, t, t, VT1);
            v3(N_ORR16B, t, t, VT2);
            v3(N_TBL | 1u << 13, t, YL, t); // two registers
        }
        vmov(d, VT3);
        ystore(d, YD);
        return;
    case 0x50c: case 0x50d: case 0x545 ... 0x547:
        s = ysrc(l);
        if (l && !I->mem) yload(I->rm, YH);
        if (l) yload(v, YD);
        for (int h = l; h >= 0; h--) {
            if (op < 0x540) permil(op & 1, h ? YD : VT3, h ? YD : v, h ? YH : s);
            else shift_each(op, I->vex >> 1, h ? YD : VT3, h ? YD : v, h ? YH : s);
        }
        vmov(d, VT3);
        if (l) ystore(d, YD);
        else yclear(d);
        return;
    case 0x2c2: case 0x3c2: {
        int lg = op >> 8;
        s = I->rm;
        if (I->mem) ea(lg), mem_ls(lg, 1, 1, YL), s = YL;
        avx_cmp(VT1, v, s, imm, lg == 3);
        vmov(d, v);
        ins(lg, d, 0, VT1, 0);
        yclear(d);
        return;
    }
    case 0x15a: case 0x1e6: case 0x3e6: // from double: both halves into one register
        s = ysrc(1);
        if (!I->mem) yload(I->rm, YH);
        half(op, YE, s, 0);
        half(op, YD, YH, 0);
        ins(3, YE, 1, YD, 0);
        vmov(d, YE);
        yclear(d);
        return;
    case 0x05a: case 0x2e6: // to double
    case 0x520 ... 0x525: case 0x530 ... 0x535: {
        int lg = op < 0x500 ? 3 : (int[]){3, 2, 1, 3, 2, 3}[o & 7]; // log2 of the bytes for each half
        s = I->rm;
        if (I->mem) ea(lg + 1), mem_ls(lg + 1, 1, 1, YL), s = YL;
        e(N_EXT16B | (1u << lg) << 11 | s << 16 | s << 5 | YH);
        half(op, d, s, 0);
        half(op, YD, YH, 0);
        ystore(d, YD);
        return;
    }
    case 0x94a ... 0x94c: { // the mask is the register in the immediate
        int m = imm >> 4, lg = o == 0x4c ? 0 : o == 0x4b ? 3 : 2;
        s = ysrc(l);
        if (l) {
            if (!I->mem) yload(I->rm, YH);
            yload(v, YD);
            yload(m, YE);
            vshift(1, lg, YE, YE, 8 << lg);
            v3(N_BSL16B, YE, YH, YD);
        }
        vshift(1, lg, VT1, m, 8 << lg);
        v3(N_BSL16B, VT1, s, v);
        vmov(d, VT1);
        if (l) ystore(d, YE);
        else yclear(d);
        return;
    }
    }
    abort();
}
static void avx_op(void) {
    int op = I->opc, l = I->vex & 1, kind = avx_kind(I);
    if (!avx_checked) { // only the interpreter changes CR0, CR4 and XCR0, and it ends a block
        env_ls(2, 1, T0, offsetof(CPU, avx_slow));
        slow_if(0, 1, T0);
        avx_checked = 1;
    }
    in_avx = 1;
    switch (kind) {
    case AVX_BINARY: avx_binary(op, l); break;
    case AVX_UNARY: avx_unary(op, l); break;
    case AVX_LOAD: avx_move(op, l, 0); break;
    case AVX_STORE: avx_move(op, l, 1); break;
    case AVX_MERGE: avx_plain(op, 1); break;
    case AVX_PLAIN: avx_plain(op, 0); break;
    case AVX_FMA: avx_fma(op, l); break;
    default: avx_own(op, l);
    }
    in_avx = 0;
}
