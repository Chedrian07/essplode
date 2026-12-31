// SPDX-License-Identifier: GPL-3.0-only
// Random x86-64 instructions and register states for the differential tests.
#pragma once
#include "../src/cpu.h"
#include <string.h>
#define DATA_VA 0x200000000ull // 64 KiB of data; pointers start in the middle
#define CODE_VA 0x210000000ull
#define DATA_SZ 0x10000
static int gen_mode = 8; // 4: a 32-bit program, at DATA32
#define DATA32 0x80000000ull
#define CODE32 (DATA32 + CODE_VA - DATA_VA)
typedef struct {
    u64 r[16];
    u64 fl;
    Xmm x[16];
    u64 mm[8];
    u16 fcw, fsw;
#ifdef YMM
    Xmm yh[16]; // at 464
#endif
} State;
static u64 rng_s = 88172645463325252ull;
static inline u64 rnd(void) {
    rng_s ^= rng_s << 13;
    rng_s ^= rng_s >> 7;
    rng_s ^= rng_s << 17;
    return rng_s * 0x2545F4914F6CDD1Dull >> 3 ^ rng_s >> 40;
}
static inline u32 rn(u32 n) {
    return rnd() % n;
}
static inline u64 rval(void) {
    static const u64 k[] = {0, 1, ~0ull, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 1ull << 63, ~0ull >> 1, 0x100, 0x10000, 1ull << 32, 2, 8, 31, 32, 63, 64};
    switch (rn(4)) {
    case 0: return k[rn(sizeof k / 8)];
    case 1: return rn(256);
    case 2: return (s64)(s32)rnd();
    }
    return rnd() ^ rnd() << 32;
}
static inline void rxmm(Xmm *x) {
    static const double d[] = {0, -0.0, 1, -1, 1.5, 2.5, -2.5, 1e10, -1e10, 1e300, 3e-300, 2147483647, 2147483648.0, -2147483648.0, -2147483649.0, 9.3e18, 0.1, 1.0 / 3, __builtin_inf(), -__builtin_inf(), __builtin_nan("5")};
    switch (rn(4)) {
    case 0: {
        static const u64 db[] = {1, 0x8000000000000001ull, 0x000fffffffffffffull, 0x0010000000000000ull, 0x7ff0000000000001ull, 0x7ff8000000000001ull, 0x7fefffffffffffffull, 0x3ff8000000000000ull, 0x4004000000000000ull};
        x->lf[0] = d[rn(21)], x->lf[1] = d[rn(21)];
        if (!rn(2))
            x->q[rn(2)] = db[rn(9)];
        break;
    }
    case 1: {
        static const u32 fb[] = {1, 0x80000001, 0x007fffff, 0x00800000, 0x7f800001, 0x7fc00001, 0xffc00001, 0x7f7fffff, 0x3fc00000, 0x40200000, 0xbfa00000, 0, 0x80000000};
        for (int i = 0; i < 4; i++)
            if (rn(2))
                x->d[i] = fb[rn(13)];
            else
                x->f[i] = d[rn(21)];
        break;
    }
    case 2: for (int i = 0; i < 4; i++) x->f[i] = (s32)rnd() / 65536.0f; break;
    default: x->q[0] = rval(), x->q[1] = rval();
    }
}
/* RBX RSI RDI R13: pointers; R12: a small index; RSP: a stack. Instructions leave them alone, except push and pop. */
#define PROTECTED (1 << 3 | 1 << 4 | 1 << 6 | 1 << 7 | 1 << 12 | 1 << 13)
static inline void rstate(State *s) {
    for (int i = 0; i < 16; i++)
        s->r[i] = rval(), rxmm(&s->x[i]);
    for (int j = 0; j < 8; j++) s->mm[j] = s->x[j].q[0];
    s->fcw = rnd(), s->fsw = rnd();
    s->r[3] = DATA_VA + 0x4000 + rn(64) * 16;
    s->r[6] = DATA_VA + 0x5000 + rn(64) * 16;
    s->r[7] = DATA_VA + 0x6000 + rn(64) * 16;
    s->r[13] = DATA_VA + 0x7000 + rn(64) * 16;
    s->r[12] = rn(64);
    s->r[4] = DATA_VA + 0xc000;
    s->fl = (rnd() & STATUS) | 0x202;
    if (gen_mode == 4) {
        for (int i = 0; i < 8; i++)
            s->r[i] = i == 3 || i == 4 || i == 6 || i == 7 ? s->r[i] - DATA_VA + DATA32 : (u32)s->r[i];
        s->r[5] = rn(64);
    }
}
typedef struct {
    u16 op;     // maps: 1 0F, 2 0F38, 3 0F3A, 4 scalar VEX
    u8 pfx;     // allowed prefixes: 1 none, 2 66, 4 F3, 8 F2
    u8 kind;    // below
    s8 ext;     // ModRM.reg, or -1
} Tmpl;
enum { M_RM = 1, I8 = 2, IZ = 4, MEMONLY = 8, REGONLY = 16, SSEK = 32, FPK = 64 };
static const Tmpl T[] = {
    {0x112, 12, M_RM | SSEK, -1}, {0x116, 4, M_RM | SSEK, -1}, {0x17c, 10, M_RM | SSEK, -1}, {0x17d, 10, M_RM | SSEK, -1},
    {0x1d0, 10, M_RM | SSEK, -1}, {0x1f0, 8, M_RM | SSEK | MEMONLY, -1}, {0x22a, 2, M_RM | SSEK | MEMONLY, -1}, {0x200, 3, M_RM | SSEK, -1},
    {0x201, 3, M_RM | SSEK, -1}, {0x202, 3, M_RM | SSEK, -1}, {0x203, 3, M_RM | SSEK, -1}, {0x204, 3, M_RM | SSEK, -1},
    {0x205, 3, M_RM | SSEK, -1}, {0x206, 3, M_RM | SSEK, -1}, {0x207, 3, M_RM | SSEK, -1}, {0x208, 3, M_RM | SSEK, -1},
    {0x209, 3, M_RM | SSEK, -1}, {0x20a, 3, M_RM | SSEK, -1}, {0x20b, 3, M_RM | SSEK, -1}, {0x210, 2, M_RM | SSEK, -1},
    {0x214, 2, M_RM | SSEK, -1}, {0x215, 2, M_RM | SSEK, -1}, {0x217, 2, M_RM | SSEK, -1}, {0x21c, 3, M_RM | SSEK, -1},
    {0x21d, 3, M_RM | SSEK, -1}, {0x21e, 3, M_RM | SSEK, -1}, {0x220, 2, M_RM | SSEK, -1}, {0x221, 2, M_RM | SSEK, -1},
    {0x222, 2, M_RM | SSEK, -1}, {0x223, 2, M_RM | SSEK, -1}, {0x224, 2, M_RM | SSEK, -1}, {0x225, 2, M_RM | SSEK, -1},
    {0x228, 2, M_RM | SSEK, -1}, {0x229, 2, M_RM | SSEK, -1},
    {0x22b, 2, M_RM | SSEK, -1}, {0x230, 2, M_RM | SSEK, -1}, {0x231, 2, M_RM | SSEK, -1}, {0x232, 2, M_RM | SSEK, -1},
    {0x233, 2, M_RM | SSEK, -1}, {0x234, 2, M_RM | SSEK, -1}, {0x235, 2, M_RM | SSEK, -1}, {0x237, 2, M_RM | SSEK, -1},
    {0x238, 2, M_RM | SSEK, -1}, {0x239, 2, M_RM | SSEK, -1}, {0x23a, 2, M_RM | SSEK, -1}, {0x23b, 2, M_RM | SSEK, -1},
    {0x23c, 2, M_RM | SSEK, -1}, {0x23d, 2, M_RM | SSEK, -1}, {0x23e, 2, M_RM | SSEK, -1}, {0x23f, 2, M_RM | SSEK, -1},
    {0x240, 2, M_RM | SSEK, -1}, {0x241, 2, M_RM | SSEK, -1}, {0x308, 2, M_RM | SSEK | I8, -1}, {0x309, 2, M_RM | SSEK | I8, -1},
    {0x30a, 2, M_RM | SSEK | I8, -1}, {0x30b, 2, M_RM | SSEK | I8, -1}, {0x30c, 2, M_RM | SSEK | I8, -1}, {0x30d, 2, M_RM | SSEK | I8, -1},
    {0x30e, 2, M_RM | SSEK | I8, -1}, {0x30f, 3, M_RM | SSEK | I8, -1}, {0x314, 2, M_RM | SSEK | I8, -1}, {0x315, 2, M_RM | SSEK | I8, -1},
    {0x316, 2, M_RM | SSEK | I8, -1}, {0x317, 2, M_RM | SSEK | I8, -1}, {0x320, 2, M_RM | SSEK | I8, -1}, {0x321, 2, M_RM | SSEK | I8, -1},
    {0x322, 2, M_RM | SSEK | I8, -1}, {0x340, 2, M_RM | SSEK | I8, -1}, {0x341, 2, M_RM | SSEK | I8, -1}, {0x342, 2, M_RM | SSEK | I8, -1},
    {0x2db, 2, M_RM | SSEK, -1}, {0x2dc, 2, M_RM | SSEK, -1}, {0x2dd, 2, M_RM | SSEK, -1}, {0x2de, 2, M_RM | SSEK, -1}, {0x2df, 2, M_RM | SSEK, -1},
    {0x344, 2, M_RM | SSEK | I8, -1}, {0x344, 2, M_RM | SSEK | I8, -1}, {0x3df, 2, M_RM | SSEK | I8, -1},
    {0x360, 2, M_RM | SSEK | I8, -1}, {0x361, 2, M_RM | SSEK | I8, -1}, {0x362, 2, M_RM | SSEK | I8, -1}, {0x363, 2, M_RM | SSEK | I8, -1},
    {0x1b8, 4, M_RM, -1}, {0x1bc, 4, M_RM, -1}, {0x1bd, 4, M_RM, -1}, {0x2f0, 3, M_RM | MEMONLY, -1},
    {0x2f0, 8, M_RM, -1}, {0x2f1, 3, M_RM | MEMONLY, -1}, {0x2f1, 8, M_RM, -1}, {0x4f2, 1, M_RM, -1},
    {0x4f5, 13, M_RM, -1}, {0x4f6, 8, M_RM, -1}, {0x4f7, 15, M_RM, -1}, {0x4f0, 8, M_RM, -1},
    {0x4f3, 1, M_RM, 1}, {0x4f3, 1, M_RM, 2}, {0x4f3, 1, M_RM, 3},
#define ALU8(b) {b, 1, M_RM, -1}, {b + 1, 3, M_RM, -1}, {b + 2, 1, M_RM, -1}, {b + 3, 3, M_RM, -1}, {b + 4, 1, I8, -1}, {b + 5, 3, IZ, -1}
    ALU8(0x00), ALU8(0x08), ALU8(0x10), ALU8(0x18), ALU8(0x20), ALU8(0x28), ALU8(0x30), ALU8(0x38),
    {0x80, 1, M_RM | I8, -1}, {0x81, 3, M_RM | IZ, -1}, {0x83, 3, M_RM | I8, -1}, {0x83, 3, M_RM | I8, -1},
    {0xd9, 1, M_RM | MEMONLY, 5}, {0xd9, 1, M_RM | MEMONLY, 7},
    {0x84, 1, M_RM, -1}, {0x85, 3, M_RM, -1}, {0x86, 1, M_RM, -1}, {0x87, 3, M_RM, -1}, {0x88, 1, M_RM, -1}, {0x89, 3, M_RM, -1},
    {0x8a, 1, M_RM, -1}, {0x8b, 3, M_RM, -1}, {0x8d, 3, M_RM | MEMONLY, -1}, {0x63, 1, M_RM, -1}, {0x69, 3, M_RM | IZ, -1}, {0x6b, 3, M_RM | I8, -1},
    {0x8f, 1, M_RM | MEMONLY, 0},
    {0x98, 3, 0, -1}, {0x99, 3, 0, -1}, {0xd7, 1, 0, -1}, {0x9e, 1, 0, -1}, {0x9f, 1, 0, -1}, {0xa8, 1, I8, -1}, {0xa9, 3, IZ, -1},
    {0xc0, 1, M_RM | I8, -1}, {0xc1, 3, M_RM | I8, -1}, {0xd0, 1, M_RM, -1}, {0xd1, 3, M_RM, -1}, {0xd2, 1, M_RM, -1}, {0xd3, 3, M_RM, -1},
    {0xc1, 3, M_RM | I8, 4}, {0xc1, 3, M_RM | I8, 5}, {0xc1, 3, M_RM | I8, 7}, {0xc6, 1, M_RM | I8, 0}, {0xc7, 3, M_RM | IZ, 0},
    {0xf5, 1, 0, -1}, {0xf8, 1, 0, -1}, {0xf9, 1, 0, -1}, {0xf6, 1, M_RM | I8, 0}, {0xf7, 3, M_RM | IZ, 0},
    {0xf6, 1, M_RM, 2}, {0xf7, 3, M_RM, 2}, {0xf6, 1, M_RM, 3}, {0xf7, 3, M_RM, 3}, {0xf6, 1, M_RM, 4}, {0xf7, 3, M_RM, 4}, {0xf6, 1, M_RM, 5}, {0xf7, 3, M_RM, 5},
    {0xfe, 1, M_RM, 0}, {0xff, 3, M_RM, 0}, {0xfe, 1, M_RM, 1}, {0xff, 3, M_RM, 1}, {0x50, 3, 0, -1}, {0x58, 3, 0, -1}, {0xff, 1, M_RM, 6}, {0x68, 1, IZ, -1}, {0x6a, 1, I8, -1},
    {0x9c, 1, 0, -1}, {0xb0, 1, I8, -1}, {0xb8, 1, IZ, -1},
    {0x140, 3, M_RM, -1}, {0x140, 3, M_RM, -1}, {0x190, 1, M_RM, 0}, {0x190, 1, M_RM, 0}, {0x1a3, 3, M_RM, -1}, {0x1ab, 3, M_RM, -1}, {0x1b3, 3, M_RM, -1}, {0x1bb, 3, M_RM, -1}, {0x1ba, 3, M_RM | I8, 4},
    {0x1ba, 3, M_RM | I8, 5}, {0x1ba, 3, M_RM | I8, 6}, {0x1ba, 3, M_RM | I8, 7}, {0x1a4, 3, M_RM | I8, -1}, {0x1a5, 3, M_RM, -1}, {0x1ac, 3, M_RM | I8, -1}, {0x1ad, 3, M_RM, -1},
    {0x1af, 3, M_RM, -1}, {0x1b0, 1, M_RM, -1}, {0x1b1, 3, M_RM, -1}, {0x1b6, 3, M_RM, -1}, {0x1b7, 1, M_RM, -1}, {0x1be, 3, M_RM, -1}, {0x1bf, 1, M_RM, -1},
    {0x1bc, 3, M_RM, -1}, {0x1bd, 3, M_RM, -1}, {0x1c0, 1, M_RM, -1}, {0x1c1, 3, M_RM, -1}, {0x1c8, 1, 0, -1}, {0x11f, 3, M_RM | MEMONLY, 0},
#define S(o, p) {0x100 | o, p, M_RM | SSEK, -1}
#define SI(o, p) {0x100 | o, p, M_RM | SSEK | I8, -1}
#define F(o, p) {0x100 | o, p, M_RM | SSEK | FPK, -1}
    S(0x10, 15), S(0x11, 15), S(0x28, 3), S(0x29, 3), {0x112, 3, M_RM | SSEK | MEMONLY, -1}, {0x116, 3, M_RM | SSEK | MEMONLY, -1}, {0x112, 1, M_RM | SSEK | REGONLY, -1}, {0x116, 1, M_RM | SSEK | REGONLY, -1}, {0x113, 3, M_RM | SSEK | MEMONLY, -1}, {0x117, 3, M_RM | SSEK | MEMONLY, -1},
    S(0x14, 3), S(0x15, 3), S(0x2a, 12), S(0x2c, 12), S(0x2d, 12), S(0x2e, 3), S(0x2f, 3), {0x150, 3, M_RM | SSEK | REGONLY, -1}, F(0x51, 15), F(0x52, 5), F(0x53, 5),
    S(0x54, 3), S(0x55, 3), S(0x56, 3), S(0x57, 3), F(0x58, 15), F(0x59, 15), F(0x5a, 15), S(0x5b, 7), F(0x5c, 15), F(0x5d, 15), F(0x5e, 15), F(0x5f, 15),
    S(0x60, 2), S(0x61, 2), S(0x62, 2), S(0x63, 2), S(0x64, 2), S(0x65, 2), S(0x66, 2), S(0x67, 2), S(0x68, 2), S(0x69, 2), S(0x6a, 2), S(0x6b, 2), S(0x6c, 2), S(0x6d, 2), S(0x6e, 2), S(0x6f, 6), SI(0x70, 14),
    {0x171, 2, M_RM | SSEK | REGONLY | I8, 2}, {0x171, 2, M_RM | SSEK | REGONLY | I8, 4}, {0x171, 2, M_RM | SSEK | REGONLY | I8, 6}, {0x172, 2, M_RM | SSEK | REGONLY | I8, 2}, {0x172, 2, M_RM | SSEK | REGONLY | I8, 4}, {0x172, 2, M_RM | SSEK | REGONLY | I8, 6},
    {0x173, 2, M_RM | SSEK | REGONLY | I8, 2}, {0x173, 2, M_RM | SSEK | REGONLY | I8, 3}, {0x173, 2, M_RM | SSEK | REGONLY | I8, 6}, {0x173, 2, M_RM | SSEK | REGONLY | I8, 7},
    S(0x74, 2), S(0x75, 2), S(0x76, 2), S(0x7e, 6), S(0x7f, 6), SI(0xc2, 15), {0x1c4, 2, M_RM | SSEK | I8, -1}, {0x1c5, 2, M_RM | SSEK | I8 | REGONLY, -1}, SI(0xc6, 3),
    S(0xd1, 2), S(0xd2, 2), S(0xd3, 2), S(0xd4, 2), S(0xd5, 2), S(0xd6, 2), {0x1d7, 2, M_RM | SSEK | REGONLY, -1}, S(0xd8, 2), S(0xd9, 2), S(0xda, 2), S(0xdb, 2), S(0xdc, 2), S(0xdd, 2), S(0xde, 2), S(0xdf, 2),
    S(0xe0, 2), S(0xe1, 2), S(0xe2, 2), S(0xe3, 2), S(0xe4, 2), S(0xe5, 2), S(0xe6, 14), {0x1e7, 2, M_RM | SSEK | MEMONLY, -1}, S(0xe8, 2), S(0xe9, 2), S(0xea, 2), S(0xeb, 2), S(0xec, 2), S(0xed, 2), S(0xee, 2), S(0xef, 2),
    /* MMX */ S(0x60, 1), S(0x61, 1), S(0x62, 1), S(0x63, 1), S(0x64, 1), S(0x65, 1), S(0x66, 1), S(0x67, 1), S(0x68, 1), S(0x69, 1), S(0x6a, 1), S(0x6b, 1), S(0x6e, 1), S(0x6f, 1), S(0x74, 1), S(0x75, 1), S(0x76, 1), S(0x7f, 1), S(0xd1, 1), S(0xd2, 1), S(0xd3, 1), S(0xd5, 1), S(0xd8, 1), S(0xd9, 1), S(0xda, 1), S(0xdb, 1), S(0xdc, 1), S(0xdd, 1), S(0xde, 1), S(0xdf, 1), S(0xe0, 1), S(0xe1, 1), S(0xe2, 1), S(0xe3, 1), S(0xe4, 1), S(0xe5, 1), S(0xe8, 1), S(0xe9, 1), S(0xea, 1), S(0xeb, 1), S(0xec, 1), S(0xed, 1), S(0xee, 1), S(0xef, 1), S(0xf1, 1), S(0xf2, 1), S(0xf3, 1), S(0xf5, 1), S(0xf6, 1), S(0xf8, 1), S(0xf9, 1), S(0xfa, 1), S(0xfc, 1), S(0xfd, 1), S(0xfe, 1), SI(0x70, 1), {0x1c4, 1, M_RM | SSEK | I8, -1}, {0x1e7, 1, M_RM | SSEK | MEMONLY, -1},
    {0x171, 1, M_RM | SSEK | REGONLY | I8, 2}, {0x171, 1, M_RM | SSEK | REGONLY | I8, 4}, {0x171, 1, M_RM | SSEK | REGONLY | I8, 6}, {0x172, 1, M_RM | SSEK | REGONLY | I8, 2}, {0x172, 1, M_RM | SSEK | REGONLY | I8, 4}, {0x172, 1, M_RM | SSEK | REGONLY | I8, 6}, {0x173, 1, M_RM | SSEK | REGONLY | I8, 2}, {0x173, 1, M_RM | SSEK | REGONLY | I8, 6}, {0x177, 1, 0, -1},
    S(0xf1, 2), S(0xf2, 2), S(0xf3, 2), S(0xf4, 2), S(0xf5, 2), S(0xf6, 2), S(0xf8, 2), S(0xf9, 2), S(0xfa, 2), S(0xfb, 2), S(0xfc, 2), S(0xfd, 2), S(0xfe, 2),
};
#define NT_ (int)(sizeof T / sizeof *T)
/* Registers an instruction writes, as a mask. */
static inline u32 writes(const Insn *i) {
    u32 w = 0;
#define WR(r) (1u << (i->osz == 1 && !i->rex && (r) >= 4 ? (r) & 3 : (r)))
    if (i->op == O_SSE) {
        int op = i->opc;
        if (op == 0x10f3) return 1 << i->sub;
        if (op == 0x13f6) return (1 << i->reg) | (1 << i->sub);
        if (op >= 0xc00) return op == 0xcf1 ? 0 : 1 << i->reg;
        if (op >= 0x914 && op <= 0x917 && !i->mem) return 1 << i->rm;
        if (op >= 0x400) return op == 0x961 || op == 0x963 ? 2 : 0;
        int o = i->opc & 0xff;
        if (o == 0x2c || o == 0x2d || o == 0x50 || o == 0xd7 || o == 0xc5)
            w |= 1 << i->reg;
        if (i->opc == 0x17e && !i->mem)
            w |= 1 << i->rm;
        return w;
    }
    if (i->dk == K_REG)
        w |= WR(i->reg);
    if (i->dk == K_RM && !i->mem)
        w |= WR(i->rm);
    if (i->op == O_XCHG || i->op == O_XADD)
        w |= WR(i->reg);
    if (i->op == O_SYS && i->opc == 0xd7)
        w |= 1u << RAX;
    if ((i->op == O_ALU && i->sub == CMP) || i->op == O_TEST || (i->op == O_BT && !i->sub) || i->op == O_MUL || i->op == O_IMUL1 ||
        i->op == O_DIV || i->op == O_IDIV)
        w = 0;
    return w;
}
/* Flags an instruction leaves undefined (or that differ between processors). */
static inline u32 undefined(const Insn *i, u32 cl) {
    if (i->op == O_SSE) {
        switch (i->opc) {
        case 0xcbc: case 0xcbd: return OF | SF | AF | PF;
        case 0x10f7: return SF | AF | PF;
        case 0x10f2: case 0x10f3: case 0x10f5: return AF | PF;
        }
    }
    int n = i->osz == 8 ? 63 : 31, k = (i->sk == K_CL ? cl : (u32)i->imm) & n, bits = i->osz * 8;
    switch (i->op) {
    case O_ALU: return i->sub == AND || i->sub == OR || i->sub == XOR ? AF : 0;
    case O_TEST: return AF;
    case O_SHIFT:
        if (!k)
            return 0;
        return (i->sub >= 4 ? AF : 0) | (k != 1 ? OF : 0) | (k >= bits && i->sub >= 4 && i->sub != 7 ? CF : 0);
    case O_SHLD:
    case O_SHRD: return !k ? 0 : AF | (k != 1 ? OF : 0);
    case O_MUL:
    case O_IMUL1:
    case O_IMUL: return SF | ZF | AF | PF;
    case O_DIV:
    case O_IDIV: return STATUS;
    case O_BT: return OF | SF | AF | PF;
    case O_BSF:
    case O_BSR: return CF | OF | SF | AF | PF;
    }
    return 0;
}
/* One instruction at p. seq: it is part of a sequence, so it must not disturb the protected registers. */
static inline int gen_insn(u8 *p, Insn *i, int seq) {
    if (seq && !rn(64)) { // LOOPNE, LOOPE, LOOP or J[E/R]CXZ over MOV AL, imm8
        u8 *q = p;
        if (gen_mode == 8 && rn(2))
            *q++ = 0x67;
        *q++ = 0xe0 + rn(4);
        *q++ = 2;
        *q++ = 0xb0;
        *q++ = rnd();
        x86_decode_mode(i, p, 15, gen_mode);
        return q - p;
    }
    if (seq && !rn(128)) {
        // Keep the save/restore together so both passes start with the same MXCSR.
        static const u8 code[] = {
            0x0f, 0xae, 0x1b,             // stmxcsr [rbx]
            0xc7, 0x43, 4, 0, 0, 0, 0,   // mov dword [rbx+4], imm32
            0x0f, 0xae, 0x53, 4,          // ldmxcsr [rbx+4]
            0x0f, 0xae, 0x5b, 8,          // stmxcsr [rbx+8]
            0xc7, 0x43, 12, 0, 0, 0xc0, 0x3f, // mov dword [rbx+12], 1.5f
            0xf3, 0x0f, 0x2d, 0x43, 12,  // cvtss2si eax, [rbx+12]
            0xc7, 0x43, 16, 1, 0, 0, 0,  // smallest positive subnormal
            0x0f, 0x52, 0x43, 16,         // rsqrtps xmm0, [rbx+16]
            0x0f, 0x53, 0x4b, 16,         // rcpps xmm1, [rbx+16]
            0x0f, 0xae, 0x13,             // ldmxcsr [rbx]
        };
        u32 mxcsr = 0x1f80 | rn(0x10000);
        memcpy(p, code, sizeof code);
        memcpy(p + 6, &mxcsr, 4);
        p[24] |= rn(2) << 7; // test rounding in both directions
        x86_decode_mode(i, p, 15, gen_mode);
        return sizeof code;
    }
    if (seq && gen_mode == 8 && !rn(128)) { // POPFQ over the stack: CPL 3 in the batch runs, the interpreter's TF case included
        *p = 0x9d;
        x86_decode_mode(i, p, 15, gen_mode);
        return 1;
    }
    for (;;) {
        const Tmpl *t = &T[rn(NT_)];
        u8 *q = p;
        int px;
        do
            px = rn(4);
        while (!(t->pfx >> px & 1));
        int o = t->op & 0xff, two = t->op >> 8, rex = rn(3) ? 0x40 | rn(16) : 0;
        if (gen_mode == 4)
            rex = 0;
        if (t->op == 0x50 || t->op == 0x58 || t->op == 0xb0 || t->op == 0xb8 || t->op == 0x1c8)
            o += rn(8);
        if (t->op == 0x140 || t->op == 0x190)
            o += rn(16);
        if (gen_mode == 4 && t->op == 0x98)
            o = 0x40 + rn(16);
        if ((t->op == 0x1b8 || t->op == 0x1bc || t->op == 0x1bd || (t->op == 0x2f1 && px == 3)) && px >= 2 && rn(3) == 0)
            *q++ = 0x66;
        if (px && two != 4)
            *q++ = (const u8[]){0, 0x66, 0xf3, 0xf2}[px];
        u8 m = 0, sib = 0;
        int disp = 0, dn = 0, hs = 0;
        if (t->kind & M_RM) {
            int reg = t->ext >= 0 ? t->ext : (int)rn(8), memf = t->kind & MEMONLY || (!(t->kind & REGONLY) && rn(3) == 0);
            if (!memf)
                m = 0xc0 | reg << 3 | rn(8);
            else {
                static const u8 base[] = {3, 6, 7, 13};
                int b = base[rn(gen_mode == 4 ? 3 : 4)], ix = rn(3) == 0;
                if (t->op == 0x8f && rn(2))
                    b = RSP;
                int al = t->kind & SSEK && !(t->op == 0x110 || t->op == 0x111 || (px >= 2 && t->op != 0x15b && t->op != 0x170 && t->op != 0x1e6));
                if (((t->op == 0x112 || t->op == 0x116) && px == 2) || t->op == 0x17c || t->op == 0x17d || t->op == 0x1d0)
                    al = 1;
                if (al)
                    ix = 0;
                rex |= b == 13 ? 0x41 : 0;
                if (b != 13)
                    rex &= ~1;
                rex &= ~2;
                dn = rn(2) ? 1 : 4;
                disp = dn == 1 ? (s8)rnd() : (int)rn(2000) - 1000;
                if (al)
                    disp &= ~15;
                m = (dn == 1 ? 0x40 : 0x80) | reg << 3 | (ix ? 4 : b & 7);
                if (b == RSP && !ix)
                    sib = 0x24, hs = 1;
                if (ix) {
                    rex |= 0x42;
                    sib = rn(4) << 6 | (gen_mode == 4 ? 5 : 12 & 7) << 3 | (b & 7);
                    hs = 1;
                }
                if (gen_mode == 4) {
                    rex = 0;
                    if (b != RSP && rn(4) == 0) { // without a base
                        disp += (u32)DATA32 + 0x4400, dn = 4;
                        if (al)
                            disp &= ~15;
                        m = reg << 3 | (ix ? 4 : 5), sib = (sib & ~7) | 5;
                    }
                }
            }
        }
        if (two == 4) {
            int v = o == 0xf0 ? 0 : rn(gen_mode == 4 ? 8 : 16);
            *q++ = 0xc4;
            *q++ = (~rex & 7) << 5 | (o == 0xf0 ? 3 : 2);
            *q++ = (rex & 8) << 4 | (15-v) << 3 | px;
        } else {
            if (rex) *q++ = rex | 0x40;
            if (two) *q++ = 0x0f;
            if (two >= 2) *q++ = two == 2 ? 0x38 : 0x3a;
        }
        *q++ = o;
        if (t->kind & M_RM)
            *q++ = m;
        if (hs)
            *q++ = sib;
        memcpy(q, &disp, dn);
        q += dn;
        int isz = t->kind & I8 ? 1 : t->kind & IZ ? 4 : 0;
        u64 iv = rval();
        if (two && (t->op == 0x171 || t->op == 0x172 || t->op == 0x173) && rn(2))
            iv &= 15;
        memcpy(q, &iv, 8);
        int l = x86_decode_mode(i, p, 15, gen_mode);
        if (l <= 0 || i->op == O_UD || (i->op == O_SYS && i->opc != 0xd7) || (!seq && i->op == O_X87))
            continue;
        (void)isz;
        if (writes(i) & (seq ? PROTECTED | (gen_mode == 4) << 5 : 1 << 4) || (i->op == O_PUSH && i->sk == K_RM && !i->mem && i->rm == 4))
            continue;
        if (i->op == O_BT && i->mem && i->sk == K_REG) { // the bit offset reaches far
            if (i->reg != (gen_mode == 4 ? 5 : 12))
                continue;
        }
        if (i->op == O_XADD && !i->mem && i->rm == i->reg)
            continue;
        if ((i->opc == 0x63 && i->osz != 8) || (gen_mode == 4 && (i->op == O_PUSHF || i->op == O_POPF))) // without REX.W the manual says 32 bits, and Rosetta extends to 64
            continue;
        if (i->op == O_BSWAP && i->osz == 2)
            continue;
        if ((i->op == O_SHLD || i->op == O_SHRD) && i->osz == 2) // counts over 16 are undefined
            continue;
        if (i->op == O_SSE && (i->opc & 0xff) == 0xc2 && i->imm > 7)
            p[l - 1] &= 7, i->imm &= 7;
        return l;
    }
}
