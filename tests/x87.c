// SPDX-License-Identifier: GPL-3.0-only
// x87: the interpreter against Rosetta 2. Built twice: for x86_64 it executes the cases and writes the results, for ARM
// it runs them through the interpreter and compares with the other one's output on stdin.
#ifdef __x86_64__
#include "../src/cpu.h"
#else
#include "../src/interp.c"
#include "../src/mmu.h"
u64 host_ns(void) { return 0; }
int ncpu = 1;
int pc_hyperv;
int pc_hv_msr(CPU *c, u32 m, u64 *v, int write) { return 0; }
void pc_tscdeadline(CPU *c, u64 v) { (void)c, (void)v; }
u64 pc_tscdeadline_rd(CPU *c) { (void)c; return 0; }
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
static u64 s = 0x1234567;
static u64 rnd(void) { s ^= s << 13, s ^= s >> 7, s ^= s << 17; return s * 0x2545F4914F6CDD1Dull >> 5; }
static F80 rf(void) {
    F80 v = {rnd() << 5 ^ rnd(), 0};
    int k = rnd() % 16;
    if (k < 3) v.m &= ~0ull << (rnd() % 64);
    if (k == 4) v.m = 0;
    if (k == 5) { // where a carry or a division's guess goes furthest
        static const u64 edge[] = {0, 1, 0xffffffff, 0xfffffffe, 0x100000000, ~0ull, ~1ull, ~0ull << 11, ~0ull << 10, ~0ull << 40, ~0ull << 39, 0x400, 0xc00, 0x8000000000, 0x18000000000};
        v.m = edge[rnd() % 15];
    }
    v.m |= 1ull << 63;
    v.se = k < 9 ? 16383 - 70 + rnd() % 140 : k < 12 ? 16383 - 3 + rnd() % 8 : k == 12 ? rnd() & 0x7fff : k == 13 ? 16383 - 1030 + rnd() % 2080 : k == 14 ? (rnd() & 1 ? 0x7fff : 0) : 0x3fff;
    if (v.se == 0) v.m = rnd() & 1 ? 0 : v.m << 1 >> (1 + rnd() % 60);
    if (v.se == 0x7fff && rnd() & 1) v.m = 1ull << 63;
    v.se |= rnd() << 15;
    return v;
}
typedef struct { F80 a, b, c; u16 cw; u8 op[2]; u8 m[16]; u32 fl; u8 empty; } Case;
typedef struct { u16 sw, ax; u8 st[80]; u8 m[16]; u32 fl; u16 tag; } Out;
static int bad_op(const u8 *o) {
    int k = o[0] & 7, g = o[1] >> 3 & 7, r = o[1] & 7, mem = o[1] < 0xc0;
    if (mem)
        return (k == 1 && (g == 1 || g >= 4)) || (k == 3 && (g == 4 || g == 6)) || (k == 5 && g >= 4) || (k == 7 && g == 4);
    switch (k) {
    case 1: return (g == 2) || g == 3 || (g == 4 && (r == 2 || r == 3 || r > 5)) || (g == 5 && r == 7) ||
                   (g == 6 && r < 4) || (g == 7 && (r == 1 || r == 3 || r > 5)); // transcendentals are only approximate
    case 2: return g >= 4 && !(g == 5 && r == 1);
    case 3: return g == 4 || g == 7;
    case 4: return g == 2 || g == 3;
    case 5: return g == 1 || g > 5;
    case 6: return g == 2 || (g == 3 && r != 1);
    case 7: return g < 4 || (g == 4) || g == 7;
    }
    return 0;
}
static void gen(Case *c) {
    c->a = rf(), c->b = rf(), c->c = rf();
    c->cw = 0x3f | (rnd() & 1 ? 0x300 : (rnd() % 3 + (rnd() % 3 != 0)) << 8) | (rnd() & 1 ? 0 : (rnd() & 3) << 10) | 0x40;
    if ((c->cw >> 8 & 3) == 1) c->cw ^= 0x100;
    c->empty = rnd() & 3 ? 0 : rnd() & 7; // which of st(0) to st(2) are freed first
    do c->op[0] = 0xd8 + rnd() % 8, c->op[1] = rnd() & 1 ? 0xc0 | rnd() % 64 : (rnd() % 8) << 3; while (bad_op(c->op));
    if ((c->op[0] & 0xfe) == 0xda && c->op[1] >= 0xc0 && c->op[1] < 0xe0) c->empty = 0; // FCMOV: Rosetta leaves out the stack fault Intel's manual lists
    F80 t = rf();
    memcpy(c->m, &t, 10), memset(c->m + 10, 0, 6);
    if ((c->op[0] & 2) == 0 && c->op[1] < 0xc0) {
        u64 v = rnd() << 5 ^ rnd();
        if (rnd() & 3) v = (v & ~(2047ull << 52)) | (1023 - 20 + rnd() % 40) << 52;
        if (!(c->op[0] & 4)) { v = (u32)v; if (rnd() & 3) v = (v & ~(255ull << 23)) | (127 - 20 + rnd() % 40) << 23; }
        if (!(rnd() & 15)) { // NaNs of both kinds, in memory and in st(0)
            v |= c->op[0] & 4 ? 2047ull << 52 : 255u << 23;
            if (rnd() & 1) v &= ~(c->op[0] & 4 ? 1ull << 51 : 1ull << 22);
            if (rnd() & 1) c->a.se |= 0x7fff, c->a.m = (rnd() << 5 ^ rnd()) >> 2 | (2 | (rnd() & 1)) << 62;
        }
        memcpy(c->m, &v, 8);
    } else if (c->op[1] < 0xc0 && (c->op[0] & 7) != 3) {
        u64 v = (rnd() << 5 ^ rnd()) >> rnd() % 64;
        memcpy(c->m, &v, 8);
    }
    c->fl = rnd() & 0x8d5;
}
int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 100000;
    if (argc > 2) s ^= strtoull(argv[2], 0, 0) * 0x9E3779B97F4A7C15ull;
#ifdef __x86_64__
    u8 *p = mmap(0, 4096, 7, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (int i = 0; i < n; i++) {
        Case c;
        Out o;
        memset(&o, 0, sizeof o);
        gen(&c);
        u8 sv[108] __attribute__((aligned(16)));
        p[0] = c.op[0], p[1] = c.op[1], p[2] = 0xc3;
        u64 fl = c.fl | 0x202, ax = (u64)c.m;
        __asm__ volatile("fninit\n fldt %3\n fldt %4\n fldt %5\n testb $1,%8\n jz 1f\n ffree %%st(0)\n1: testb $2,%8\n jz 1f\n ffree %%st(1)\n1: testb $4,%8\n jz 1f\n ffree %%st(2)\n1: fldcw %6\n sub $128,%%rsp\n push %0\n popf\n call *%7\n pushf\n pop %0\n add $128,%%rsp\n fnsave %2"
                         : "+r"(fl), "+a"(ax), "=m"(sv) : "m"(c.c), "m"(c.b), "m"(c.a), "m"(c.cw), "r"(p), "q"(c.empty) : "memory", "cc");
        memcpy(&o.sw, sv + 4, 2), memcpy(&o.tag, sv + 8, 2);
        memcpy(o.st, sv + 28, 80), memcpy(o.m, c.m, 16);
        o.fl = fl & 0x8d5;
        fwrite(&o, sizeof o, 1, stdout);
    }
#else
    CPU *c = mmap(0, 192 << 20, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    c->ram = mmap(0, 4 << 20, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    c->ramsize = 4 << 20, c->eng_ipa = 1ull << 39;
    u64 *pt = (u64 *)c->ram;
    pt[0] = 0x1003, pt[512] = 0x2003, pt[1024] = 0x83, pt[1025] = 0x200083;
    cpu_reset(c), c->cr0 |= CR0_PG;
    int bad = 0, flags = 0;
    for (int i = 0; i < n; i++) {
        Case k;
        Out w, o;
        memset(&o, 0, sizeof o);
        gen(&k);
        if (!fread(&w, sizeof w, 1, stdin)) return printf("the oracle died at %d: %02x %02x\n", i, k.op[0], k.op[1]), 1;
        f_init(c);
        f_push(c, k.c), f_push(c, k.b), f_push(c, k.a);
        for (int j = 0; j < 3; j++) if (k.empty >> j & 1) c->ftw &= ~(1 << ((TOP + j) & 7));
        c->fcw = k.cw;
        memcpy(c->ram + 0x200000, k.op, 2), memcpy(c->ram + 0x201000, k.m, 16);
        c->r[RAX] = 0x201000, c->rip = 0x200000, c->nexc = 0;
        set_rflags(c, k.fl);
        interp_step(c);
        o.sw = c->fsw, o.tag = f_tags(c);
        for (int j = 0; j < 8; j++) memcpy(o.st + j * 10, &ST(j), 10);
        memcpy(o.m, c->ram + 0x201000, 16);
        o.fl = get_rflags(c) & 0x8d5;
        int hard = 0;
        for (int j = 0; j < 8; j++) // empty registers do not matter
            if ((w.tag >> (((w.sw >> 11) + j) & 7) * 2 & 3) == 3 && (o.tag >> (((o.sw >> 11) + j) & 7) * 2 & 3) == 3) memset(o.st + j * 10, 0, 10), memset(w.st + j * 10, 0, 10);
        hard = (o.sw ^ w.sw) & 0x7c00 & ~0 || memcmp(o.st, w.st, 80) || memcmp(o.m, w.m, 16) || o.fl != w.fl;
        if (k.empty && (o.sw ^ w.sw) & (FIE | FSF)) hard = 1; // stack faults
        // FPREM1 with exponents exactly 63 apart: Rosetta's remainder can be more than half the divisor away, which is never the nearest.
        if (k.op[0] == 0xd9 && k.op[1] == 0xf5 && (k.a.se & 0x7fff) - (k.b.se & 0x7fff) == 63) hard = 0, w.sw = o.sw;
        if (!hard && (o.sw ^ w.sw) & 0x47ff) flags++;
        if (hard || ((o.sw ^ w.sw) & 0x47ff && argc > 3)) {
            if (bad++ < 12) {
                printf("%02x %02x empty %d cw %x a %04x:%016llx b %04x:%016llx c %04x:%016llx m ", k.op[0], k.op[1], k.empty, k.cw, k.a.se, k.a.m, k.b.se, k.b.m, k.c.se, k.c.m);
                for (int j = 9; j >= 0; j--) printf("%02x", k.m[j]);
                for (int q = 0; q < 2; q++) {
                    Out *z = q ? &w : &o;
                    printf("\n  %s sw %04x fl %x m ", q ? "want" : "got ", z->sw, z->fl);
                    for (int j = 9; j >= 0; j--) printf("%02x", z->m[j]);
                    for (int r = 0; r < 4; r++) { printf("  "); for (int j = 9; j >= 0; j--) printf("%02x", z->st[r * 10 + j]); }
                }
                printf("\n");
            }
        }
    }
    printf("x87 against Rosetta: %d cases, %d different, %d more with other status flags\n", n, bad, flags);
    return bad != 0;
#endif
}
