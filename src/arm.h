// SPDX-License-Identifier: GPL-3.0-only
// ARM64 instruction encoders for the JIT. `p` is the write pointer.
#pragma once
#include "cpu.h"
#include "neon.h"
static _Thread_local u32 *p;
enum { ZR = 31, SPR = 31 };
enum { EQ, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
enum { LSL, LSR, ASR, ROR };
static inline void e(u32 x) {
    *p++ = x;
}
/* op 0 add, 1 sub; s: set flags; shifted register */
static void addsub(int sf, int op, int s, int d, int n, int m, int sh, int amt) {
    e(0x0b000000u | (u32)sf << 31 | op << 30 | s << 29 | sh << 22 | m << 16 | amt << 10 | n << 5 | d);
}
static void addsub_i(int sf, int op, int s, int d, int n, u32 imm, int sh12) { // d or n 31: SP
    e(0x11000000u | (u32)sf << 31 | op << 30 | s << 29 | sh12 << 22 | imm << 10 | n << 5 | d);
}
static void adcsbc(int sf, int op, int s, int d, int n, int m) {
    e(0x1a000000u | (u32)sf << 31 | op << 30 | s << 29 | m << 16 | n << 5 | d);
}
/* opc 0 and, 1 orr, 2 eor, 3 ands; inv: second operand inverted */
static void logic(int sf, int opc, int inv, int d, int n, int m, int sh, int amt) {
    e(0x0a000000u | (u32)sf << 31 | opc << 29 | sh << 22 | inv << 21 | m << 16 | amt << 10 | n << 5 | d);
}
/* The N:immr:imms field of a bitmask immediate, or -1. */
static int bitmask(u64 v, int sf) {
    if (!sf)
        v = (u32)v | v << 32;
    if (!v || v == ~0ull)
        return -1;
    int size = 64;
    while (size > 2) {
        int h = size / 2;
        u64 m = (1ull << h) - 1;
        if ((v & m) != (v >> h & m))
            break;
        size = h;
    }
    u64 m = size == 64 ? ~0ull : (1ull << size) - 1, x = v & m;
    int rot = 0;
    /* rotate until the run of ones starts at bit 0 and the top bit is clear */
    while (!((x & 1) && !(x >> (size - 1) & 1))) {
        x = (x >> 1 | (x & 1) << (size - 1)) & m;
        if (++rot >= size)
            return -1;
    }
    int ones = __builtin_ctzll(~x);
    if (x != (1ull << ones) - 1)
        return -1;
    int immr = (size - rot) % size, imms = (ones - 1) | (size == 64 ? 0 : ~(size * 2 - 1) & 0x3f);
    return (size == 64) << 12 | immr << 6 | imms;
}
static void logic_i(int sf, int opc, int d, int n, int enc) {
    e(0x12000000u | (u32)sf << 31 | opc << 29 | enc << 10 | n << 5 | d);
}
static void movr(int sf, int d, int m) {
    logic(sf, 1, 0, d, ZR, m, 0, 0);
}
static void movi(int d, u64 v) {
    int sf = v >> 32 != 0, enc, z = 0, f = 0;
    for (int i = 0; i < (sf ? 4 : 2); i++) {
        z += (v >> (i * 16) & 0xffff) == 0;
        f += (v >> (i * 16) & 0xffff) == 0xffff;
    }
    if (z < (sf ? 3 : 1) && f < (sf ? 3 : 1) && (enc = bitmask(v, sf)) >= 0) {
        logic_i(sf, 1, d, ZR, enc);
        return;
    }
    int inv = f > z, first = 1;
    for (int i = 0; i < (sf ? 4 : 2); i++) {
        u32 h = v >> (i * 16) & 0xffff;
        if (h == (inv ? 0xffffu : 0))
            continue;
        if (first)
            e((inv ? 0x12800000u : 0x52800000u) | (u32)sf << 31 | i << 21 | (inv ? ~h & 0xffff : h) << 5 | d);
        else
            e(0x72800000u | (u32)sf << 31 | i << 21 | h << 5 | d);
        first = 0;
    }
    if (first)
        e((inv ? 0x12800000u : 0x52800000u) | (u32)sf << 31 | d);
}
/* opc 0 sbfm, 1 bfm, 2 ubfm */
static void bfm(int sf, int opc, int d, int n, int immr, int imms) {
    e(0x13000000u | (u32)sf << 31 | opc << 29 | (u32)sf << 22 | immr << 16 | imms << 10 | n << 5 | d);
}
static void lsli(int sf, int d, int n, int k) {
    int w = sf ? 64 : 32;
    bfm(sf, 2, d, n, (w - k) % w, w - 1 - k);
}
static void lsri(int sf, int d, int n, int k) {
    bfm(sf, 2, d, n, k, sf ? 63 : 31);
}
static void asri(int sf, int d, int n, int k) {
    bfm(sf, 0, d, n, k, sf ? 63 : 31);
}
static void ubfx(int d, int n, int lsb, int w) {
    bfm(1, 2, d, n, lsb, lsb + w - 1);
}
static void bfi(int d, int n, int lsb, int w) {
    bfm(1, 1, d, n, (64 - lsb) & 63, w - 1);
}
static void extr(int sf, int d, int n, int m, int lsb) {
    e(0x13800000u | (u32)sf << 31 | (u32)sf << 22 | m << 16 | lsb << 10 | n << 5 | d);
}
static void shiftv(int sf, int op, int d, int n, int m) { // LSL LSR ASR ROR
    e(0x1ac02000u | (u32)sf << 31 | m << 16 | op << 10 | n << 5 | d);
}
static void csel(int sf, int d, int n, int m, int c) {
    e(0x1a800000u | (u32)sf << 31 | m << 16 | c << 12 | n << 5 | d);
}
static void cset(int d, int c) {
    e(0x1a800400u | ZR << 16 | (c ^ 1) << 12 | ZR << 5 | d);
}
static void rmif(int n, int rot, int mask) {
    e(0xba000400u | (rot & 63) << 15 | n << 5 | mask);
}
static void madd(int sf, int d, int n, int m, int a) {
    e(0x1b000000u | (u32)sf << 31 | m << 16 | a << 10 | n << 5 | d);
}
static void msub(int sf, int d, int n, int m, int a) {
    e(0x1b008000u | (u32)sf << 31 | m << 16 | a << 10 | n << 5 | d);
}
static void mull(int uns, int d, int n, int m) {
    e((uns ? 0x9ba07c00u : 0x9b207c00u) | m << 16 | n << 5 | d);
}
static void mulh(int uns, int d, int n, int m) {
    e((uns ? 0x9bc07c00u : 0x9b407c00u) | m << 16 | n << 5 | d);
}
static void divr(int sf, int sgn, int d, int n, int m) {
    e(0x1ac00800u | (u32)sf << 31 | sgn << 10 | m << 16 | n << 5 | d);
}
static void clz(int sf, int d, int n) {
    e(0x5ac01000u | (u32)sf << 31 | n << 5 | d);
}
static void rbit(int sf, int d, int n) {
    e(0x5ac00000u | (u32)sf << 31 | n << 5 | d);
}
static void rev(int sf, int d, int n) {
    e((sf ? 0xdac00c00u : 0x5ac00800u) | n << 5 | d);
}
/* Loads and stores. lg: log2 of the size; v: SIMD register (lg 2, 3, 4). kind: 0 store, 1 load, 2 sign-extended load to
 * 64 bits, 3 to 32 bits. */
static u32 ls_op(int lg, int kind, int v) {
    return v ? (lg == 4 ? 0x3c800000u | (kind ? 0x400000u : 0) : (u32)lg << 30 | 0x3c000000u | (kind ? 0x400000u : 0)) : (u32)lg << 30 | 0x38000000u | kind << 22;
}
static void ls_imm(int lg, int kind, int v, int t, int n, s64 off) { // the offset must fit
    u32 o = ls_op(lg, kind, v);
    if (off >= 0 && !(off & ((1 << lg) - 1)) && off >> lg < 4096)
        e(o | 0x01000000u | (u32)(off >> lg) << 10 | n << 5 | t);
    else
        e(o | ((u32)off & 0x1ff) << 12 | n << 5 | t);
}
static int ls_fits(int lg, s64 off) {
    return (off >= -256 && off < 256) || (off >= 0 && !(off & ((1 << lg) - 1)) && off >> lg < 4096);
}
static void ls_reg(int lg, int kind, int v, int t, int n, int m, int scaled) {
    e(ls_op(lg, kind, v) | 0x00206800u | m << 16 | scaled << 12 | n << 5 | t);
}
static void ls_pre(int lg, int kind, int t, int n, int off) {
    e(ls_op(lg, kind, 0) | 0xc00u | ((u32)off & 0x1ff) << 12 | n << 5 | t);
}
static void ls_post(int lg, int kind, int t, int n, int off) {
    e(ls_op(lg, kind, 0) | 0x400u | ((u32)off & 0x1ff) << 12 | n << 5 | t);
}
static void env_ls(int lg, int kind, int t, size_t off) {
    ls_imm(lg, kind, 0, t, SPR, off);
}
/* opc: 0 add, 1 clr, 2 eor, 3 set, 8 swp; acquire and release. t gets the old value. */
static void lse(int lg, int opc, int s, int t, int n) {
    e((u32)lg << 30 | 0x38e00000u | s << 16 | (opc & 7) << 12 | (opc >> 3) << 15 | n << 5 | t);
}
static void casal(int lg, int s, int t, int n) {
    e((u32)lg << 30 | 0x08e0fc00u | s << 16 | n << 5 | t);
}
static void v3(u32 op, int d, int n, int m) {
    e(op | m << 16 | n << 5 | d);
}
static void v2(u32 op, int d, int n) {
    e(op | n << 5 | d);
}
static void vmov(int d, int n) {
    if (d != n)
        v3(N_ORR16B, d, n, n);
}
/* ins Vd.T[di], Vn.T[ni]; lg: element size */
static void ins(int lg, int d, int di, int n, int ni) {
    e((N_INSE & ~0x1f0000u) | (u32)(di << (lg + 1) | 1 << lg) << 16 | (u32)(ni << lg) << 11 | n << 5 | d);
}
static void insg(int lg, int d, int di, int n) { // from a general register
    e(0x4e001c00u | (u32)(di << (lg + 1) | 1 << lg) << 16 | n << 5 | d);
}
static void umov(int lg, int d, int n, int i) {
    e(0x0e003c00u | (lg == 3 ? 1u << 30 : 0) | (u32)(i << (lg + 1) | 1 << lg) << 16 | n << 5 | d);
}
static void vshift(int kind, int lg, int d, int n, int k) { // 0 ushr, 1 sshr, 2 shl; immediate
    int bits = 8 << lg;
    e((kind == 0 ? 0x6f000400u : kind == 1 ? 0x4f000400u : 0x4f005400u) | (u32)(kind == 2 ? bits + k : 2 * bits - k) << 16 | n << 5 | d);
}
