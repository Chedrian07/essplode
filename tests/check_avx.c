// SPDX-License-Identifier: GPL-3.0-only
// AVX, AVX2, FMA and F16C in the interpreter against Rosetta 2's answers.
// The oracle is build/oracle_ymm.
//   check_avx FILE            against the recorded answers (needs no Rosetta)
//   check_avx FILE ORACLE     against Rosetta itself, and the recorded answers must agree with it
//   check_avx FILE ORACLE -w  records them again
// The cases come from a fixed seed, so FILE holds only a hash of each result. It must be recorded again when they change.
#define YMM
#include "gen.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
int ncpu = 1;
int pc_hyperv;
int pc_hv_msr(CPU *c, u32 m, u64 *v, int write) { (void)c, (void)m, (void)v, (void)write; return 0; }
void pc_tscdeadline(CPU *c, u64 v) { (void)c, (void)v; }
u64 pc_tscdeadline_rd(CPU *c) { (void)c; return 0; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
enum { RAM = 32 << 20, PER = 96, MAXF = 2048 };
static struct { u8 map, pp, o, g, l, w; } form[MAXF];
static int nform;

static int enc(u8 *p, int k, int memf) {
    int o = form[k].o, map = form[k].map, reg = form[k].g < 8 ? form[k].g : (int)rn(16), rm = rn(16), v = rn(16), x = 0;
    int op = (map == 1 ? form[k].pp << 8 : map == 2 ? 0x500 : 0x900) | o, w = form[k].w;
    if (rn(4) == 0) v = rm; // the sources and the destination in the same register, in every combination
    if (rn(4) == 0 && form[k].g >= 8) reg = rm;
    if (rn(4) == 0 && form[k].g >= 8) reg = v;
    u8 m, *q = p;
    int gath = op >= 0x590 && op <= 0x593, idx = 0, sc = rn(4); // its three registers must differ
    while (gath && (idx = rn(16), v == reg || idx == reg || idx == v)) v = rn(16);
    if (gath && !memf) return 0;
    int gpr = op == 0x22c || op == 0x22d || op == 0x32c || op == 0x32d || op == 0x050 || op == 0x150 || op == 0x1d7 || op == 0x1c5;
    if (gpr && reg == RSP) reg = RAX;
    int disp = (int)rn(2000) - 1000;
    if (memf) {
        static const u8 base[] = {3, 6, 7, 13};
        rm = base[rn(4)];
        if ((o == 0x28 || o == 0x29 || o == 0x2b || o == 0x6f || o == 0x7f || o == 0xe7 || o == 0x2a) && op != 0x26f && op != 0x27f)
            disp &= ~31; // the only ones that need it
        m = 0x80 | (reg & 7) << 3 | (gath ? 4 : rm & 7);
    } else {
        if (rm == RSP) rm = RAX; // it may be a general register that is written
        m = 0xc0 | (reg & 7) << 3 | (rm & 7);
    }
    for (int retry = 0;; retry = 1) {
        q = p;
        int vv = retry ? 0 : v;
        if (map == 1 && !w && rm < 8 && rn(2)) { // the short form
            *q++ = 0xc5;
            *q++ = (reg < 8) << 7 | (15 - vv) << 3 | form[k].l << 2 | form[k].pp;
        } else {
            *q++ = 0xc4;
            *q++ = (reg < 8) << 7 | (idx < 8) << 6 | (rm < 8) << 5 | map;
            *q++ = w << 7 | (15 - vv) << 3 | form[k].l << 2 | form[k].pp;
        }
        *q++ = o;
        if (op != 0x077) {
            *q++ = m;
            if (gath) *q++ = sc << 6 | (idx & 7) << 3 | (rm & 7);
            if (memf) memcpy(q, &disp, 4), q += 4;
        }
        Insn i;
        u8 b[16] = {0};
        memcpy(b, p, q - p);
        x = x86_decode(&i, b, 15);
        if (i.op == O_AVX) break;
        if (retry) return 0;
    }
    if (x > q - p) *q++ = op == 0x91d ? rn(8) : rn(3) ? rnd() : rn(32); // Rosetta does not ignore VCVTPS2PH's unused bits
    return x;
}
static void forms(void) { // every encoding the decoder takes as AVX, with both values of W and L where they decode
    for (int map = 1; map <= 3; map++)
        for (int pp = 0; pp < 4; pp++)
            for (int o = 0; o < 256; o++)
                for (int lw = 0; lw < 4; lw++)
                    for (int g = 0; g < 9; g++) {
                        int grp = map == 1 && (o == 0xae || (o >= 0x71 && o <= 0x73)), ok = 0;
                        if (grp ? g == 8 : g < 8) continue;
                        for (int mem = 0; mem < 2; mem++) {
                            u8 b[16] = {0xc4, 0xe0 | map, (lw & 1) << 7 | 0x78 | (lw & 2) << 1 | pp, o, (mem ? 3 : 0xc3) | (g & 7) << 3};
                            Insn i;
                            ok |= x86_decode(&i, b, 15) > 0 && i.op == O_AVX;
                            if (mem && map == 2 && o >= 0x90 && o <= 0x93) b[4] = 4; // needs a SIB byte
                            b[2] &= ~0x78; // or it has a third operand
                            ok |= x86_decode(&i, b, 15) > 0 && i.op == O_AVX;
                        }
                        // LDMXCSR would change the reference's own rounding; the reciprocal estimates differ between processors
                        if (!ok || (map == 1 && (o == 0xae || o == 0x52 || o == 0x53))) continue;
                        form[nform].map = map, form[nform].pp = pp, form[nform].o = o, form[nform].g = g;
                        form[nform].l = lw >> 1, form[nform].w = lw & 1, nform++;
                    }
}
static u32 digest(const State *s, u32 flags, u64 h) {
    u64 x = h ^ flags;
    const u64 *p = (const u64 *)s->r;
    for (int k = 0; k < 16; k++) x = (x ^ p[k]) * 0x100000001b3ull, x ^= x >> 29;
    p = (const u64 *)s->x;
    for (int k = 0; k < 32; k++) x = (x ^ p[k]) * 0x100000001b3ull, x ^= x >> 29;
    p = (const u64 *)s->yh;
    for (int k = 0; k < 32; k++) x = (x ^ p[k]) * 0x100000001b3ull, x ^= x >> 29;
    return x ^ x >> 32;
}
static CPU *c;
static u8 *data, *code;
static int step(const u8 *b, const State *s, u64 cr0) { // returns the number of exceptions
    memcpy(code, b, 16);
    memcpy(c->r, s->r, 128), memcpy(c->x, s->x, 256), memcpy(c->yh, s->yh, 256);
    set_rflags(c, s->fl);
    c->cr0 = cr0, c->rip = CODE_VA, c->nexc = 0, c->halted = 0;
    interp_step(c);
    return c->nexc;
}
static int vec(const u8 *b, const State *s, u64 cr0) { // the exception's vector, or -1: the handlers are 16 bytes apart
    return step(b, s, cr0) == 1 ? (int)(c->rip - CODE_VA - 0x100) / 16 : -1;
}
static int fixed(void) { // what random cases do not reach
    int bad = 0;
    State s;
    memset(&s, 0, sizeof s);
    u64 pg = c->cr0;
    s.fl = 0x202;
    s.r[RSP] = DATA_VA + 0xc000;
    u64 *gdt = (u64 *)(data + 0x9000), *idt = (u64 *)(data + 0x8000);
    gdt[1] = 0x00af9b000000ffffull, gdt[2] = 0x00cf93000000ffffull;
    for (u64 k = 0, h; k < 32; k++)
        h = CODE_VA + 0x100 + k * 16, idt[k * 2] = (h & 0xffff) | 8 << 16 | 0x8e00ull << 32 | (h >> 16 & 0xffff) << 48, idt[k * 2 + 1] = h >> 32;
    c->gdt.base = DATA_VA + 0x9000, c->gdt.limit = 23, c->idt.base = DATA_VA + 0x8000, c->idt.limit = 511;
#define T(name, cond) if (!(cond)) printf("FAIL AVX %s\n", name), bad++
    for (int k = 0; k < 16; k++) s.x[k].q[0] = k + 1, s.x[k].q[1] = ~0ull, s.yh[k].q[0] = s.yh[k].q[1] = 0x100 + k;
    s.r[RBX] = DATA_VA + 0x1fffff0; // not mapped
    s.r[RSI] = DATA_VA + 0x4004;
    static const u8 addps[16] = {0xc5, 0xf0, 0x58, 0xc2}, addm[16] = {0xc5, 0xf0, 0x58, 0x06}, addf[16] = {0xc5, 0xf0, 0x58, 0x83, 0, 0, 0x40, 0},
                    movaps[16] = {0xc5, 0xf8, 0x28, 0x06}, zall[16] = {0xc5, 0xfc, 0x77}, zup[16] = {0xc5, 0xf8, 0x77},
                    maskm[16] = {0xc4, 0xe2, 0x71, 0x2c, 0x83, 0, 0, 0x40, 0}, bmi[16] = {0xc4, 0xe2, 0x60, 0xf2, 0xc1},
                    ldmx[16] = {0xc5, 0xf8, 0xae, 0x16}, stmx[16] = {0xc5, 0xf8, 0xae, 0x5e, 4};
    interp_avx = 0;
    T("is #UD when off", vec(addps, &s, pg) == V_UD);
    T("BMI does not depend on it", !step(bmi, &s, pg));
    interp_avx = 1;
    T("runs when on", !step(addps, &s, pg));
    T("#NM with CR0.TS", vec(addps, &s, pg | 8) == V_NM);
    c->xcr0 = 3;
    T("is #UD without YMM in XCR0", vec(addps, &s, pg) == V_UD);
    c->xcr0 = 7, c->cr4 &= ~(1ull << 18);
    T("is #UD without CR4.OSXSAVE", vec(addps, &s, pg) == V_UD);
    c->cr4 |= 1 << 18;
    static const u8 sse[16] = {0x0f, 0x58, 0xc2};
    T("SSE keeps the upper halves", !step(sse, &s, pg) && !memcmp(c->yh, s.yh, 256));
    T("ignores CR0.EM", !step(addps, &s, pg | 4));
    T("unaligned operand", !step(addm, &s, pg));
    T("unaligned VMOVAPS faults", vec(movaps, &s, pg) == V_GP);
    T("a faulting operand", vec(addf, &s, pg) == V_PF);
    T("changes nothing on a fault", !memcmp(c->x, s.x, 256) && !memcmp(c->yh, s.yh, 256));
    static const Xmm zero[16];
    T("VZEROUPPER keeps the low halves", !step(zup, &s, pg) && !memcmp(c->x, s.x, 256) && !memcmp(c->yh, zero, 256));
    T("VZEROALL", !step(zall, &s, pg) && !memcmp(c->x, zero, 256));
    s.x[1].q[0] = s.x[1].q[1] = 0;
    T("VMASKMOVPS with an empty mask does not fault", !step(maskm, &s, pg) && !c->x[0].q[0] && !c->x[0].q[1]);
    s.x[1].d[2] = 1u << 31;
    T("VMASKMOVPS with one element faults", vec(maskm, &s, pg) == V_PF);
    static const u8 masks[16] = {0xc4, 0xe2, 0x71, 0x2e, 0x03}, rcpss[16] = {0xc5, 0xea, 0x53, 0xc1}, rsqss[16] = {0xc5, 0xea, 0x52, 0xc1},
                    ptest[16] = {0xc4, 0xe2, 0x79, 0x17, 0xc1}, testps[16] = {0xc4, 0xe2, 0x79, 0x0e, 0xc1};
    u32 *end = (u32 *)(data + 0x1fffff - 3), was = *end; // the last bytes that are mapped
    s.r[RBX] = DATA_VA + 0x1ffffc;
    s.x[1].d[0] = s.x[1].d[1] = 1u << 31, s.x[1].d[2] = 0;
    T("VMASKMOVPS that faults halfway stores nothing", vec(masks, &s, pg) == V_PF && *end == was);
    s.x[1].d[1] = 0, s.x[0].d[0] = 0xdeadbeef;
    T("VMASKMOVPS stores what the mask selects", !step(masks, &s, pg) && *end == 0xdeadbeef);
    s.x[1].d[0] = 0, s.r[RBX] = DATA_VA + 0x1fffff0;
    T("VMASKMOVPS stores nothing with an empty mask", !step(masks, &s, pg));
    s.x[1].f[0] = 4;
    T("VRCPSS", !step(rcpss, &s, pg) && c->x[0].f[0] == 0.25f && c->x[0].d[1] == s.x[2].d[1] && c->x[0].q[1] == s.x[2].q[1]);
    T("VRSQRTSS", !step(rsqss, &s, pg) && c->x[0].f[0] == 0.5f && c->x[0].d[1] == s.x[2].d[1] && c->x[0].q[1] == s.x[2].q[1]);
    s.fl = 0x202 | STATUS, s.x[0].q[0] = s.x[0].q[1] = s.x[1].q[0] = s.x[1].q[1] = 1ull << 63 | 1u << 31;
    T("VPTEST clears the other flags", !step(ptest, &s, pg) && (get_rflags(c) & STATUS) == CF);
    T("VTESTPS clears the other flags", !step(testps, &s, pg) && (get_rflags(c) & STATUS) == CF);
    /* 256 bits */
    static const u8 addy[16] = {0xc5, 0xf4, 0x58, 0x03}, stoy[16] = {0xc5, 0xfc, 0x11, 0x03}, movy[16] = {0xc5, 0xfc, 0x28, 0x06}, minpd[16] = {0xc4, 0xe2, 0xf1, 0x45, 0xc2},
                    half[16] = {0xc4, 0xe3, 0x79, 0x1d, 0xc8, 0xf8}, gat[16] = {0xc4, 0xe2, 0x75, 0x90, 0x04, 0x93}, gsame[16] = {0xc4, 0xe2, 0x7d, 0x90, 0x04, 0x93}, maskl[16] = {0xc4, 0xe2, 0x75, 0x2e, 0x03},
                    fma[16] = {0xc4, 0xe2, 0x71, 0xb9, 0xc2}, extr[16] = {0xc4, 0xe3, 0x7d, 0x19, 0xc1, 1},
                    ddup[16] = {0xc5, 0xff, 0x12, 0x03}, maskw[16] = {0x67, 0xc4, 0xe2, 0x75, 0x2c, 0x03};
    for (int k = 0; k < 16; k++) s.x[k].q[0] = s.yh[k].q[0] = k + 1, s.x[k].q[1] = s.yh[k].q[1] = 0x3f8000003f800000ull;
    u8 *last = data + 0x200000 - 32, keep[32];
    s.r[RBX] = DATA_VA + 0x200000 - 16, s.r[RSI] = DATA_VA + 0x4010;
    memset(last, 0x55, 32), memcpy(keep, last, 32);
    T("a load whose second half faults", vec(addy, &s, pg) == V_PF && c->cr2 == DATA_VA + 0x200000 && !memcmp(c->x, s.x, 256) && !memcmp(c->yh, s.yh, 256));
    T("a store whose second half faults", vec(stoy, &s, pg) == V_PF && !memcmp(last, keep, 32));
    s.r[RBX] = DATA_VA + 0x200000 - 24; // the fault's address is where the page starts
    T("a store whose last 8 bytes fault", vec(stoy, &s, pg) == V_PF && c->cr2 == DATA_VA + 0x200000 && !memcmp(last, keep, 32));
    T("VMOVDDUP reads all 32 bytes", vec(ddup, &s, pg) == V_PF && c->cr2 == DATA_VA + 0x200000);
    s.r[RBX] = DATA_VA + 0x200000 - 16;
    T("a 256-bit VMOVAPS needs 32 bytes", vec(movy, &s, pg) == V_GP);
    s.x[1].q[0] = s.x[1].q[1] = s.yh[1].q[0] = s.yh[1].q[1] = ~0ull;
    T("a masked store whose second half faults", vec(maskl, &s, pg) == V_PF && !memcmp(last, keep, 32));
    State w = s;
    w.r[RBX] = 0xfffffff0, w.x[1] = (Xmm){0}, w.yh[1] = (Xmm){.d = {~0u}};
    T("a masked load wraps with 32-bit addresses", vec(maskw, &w, pg) == V_PF && !c->cr2);
    T("VEXTRACTF128 clears the upper half", !step(extr, &s, pg) && !memcmp(&c->x[1], &s.yh[0], 16) && !c->yh[1].q[0]);
    for (int k = 0; k < 4; k++) s.x[2].d[k] = k < 3 ? k : 1 << 20, s.yh[2].d[k] = k;
    s.r[RBX] = DATA_VA + 0x4000;
    for (u32 k = 0; k < 4; k++) memcpy(data + 0x4000 + k * 4, &(u32){0x1111 * (k + 1)}, 4);
    T("a gather keeps what it has loaded before a fault", vec(gat, &s, pg) == V_PF && c->x[0].d[2] == 0x3333 && c->x[0].d[3] == s.x[0].d[3] && !c->x[1].q[0] && c->x[1].d[3] == ~0u && c->yh[1].d[3] == ~0u);
    s.x[2].d[3] = 3;
    T("a gather", !step(gat, &s, pg) && c->x[0].d[3] == 0x4444 && c->yh[0].d[3] == 0x4444 && !c->x[1].q[0] && !c->yh[1].q[1]);
    T("a gather with the mask in the destination", vec(gsame, &s, pg) == V_UD);
    s.x[1].q[0] = ~0ull, s.x[2].q[0] = 1ull << 32, s.x[2].q[1] = 1;
    T("VPSRLVQ looks at the whole count", !step(minpd, &s, pg) && !c->x[0].q[0] && c->x[0].q[1] == ~0ull >> 1);
    s.x[1].f[0] = 1.0f + 0x1p-12f;
    T("VCVTPS2PH ignores the upper bits of its immediate", !step(half, &s, pg) && c->x[0].w[0] == 0x3c00);
    s.x[0].f[0] = 0x1p-30f, s.x[1].f[0] = s.x[2].f[0] = 1;
    u32 up = 0x5f80, near = c->mxcsr;
    c->mxcsr = up;
    T("FMA rounds as MXCSR says", !step(fma, &s, pg) && c->x[0].d[0] == 0x3f800001);
    c->mxcsr = near | 1 << 15;
    s.x[1].f[0] = 0x1p-15f; // half-float denormals are kept
    T("VCVTPS2PH ignores flush to zero", !step(half, &s, pg) && c->x[0].w[0] == 0x200);
    s.x[1].f[0] = 1, c->mxcsr = near;
    T("FMA to nearest", !step(fma, &s, pg) && c->x[0].d[0] == 0x3f800000);
    s.r[RSI] = DATA_VA + 0x4004;
    u32 mx = c->mxcsr, v = 0x7f80;
    memcpy(data + 0x4004, &v, 4);
    T("VLDMXCSR", !step(ldmx, &s, pg) && c->mxcsr == v);
    T("VSTMXCSR", !step(stmx, &s, pg) && !memcmp(data + 0x4008, &v, 4));
    c->mxcsr = mx, c->cr0 = pg;
#undef T
    return bad;
}
int main(int argc, char **argv) {
    const char *file = argc > 1 ? argv[1] : "tests/fixtures/avx.bin";
    int live = argc > 2, rec = argc > 3, in[2], out[2], bad = 0;
    FILE *fi = 0, *fo = 0;
    if (live) {
        if (pipe(in) || pipe(out)) return 1;
        if (!fork()) {
            dup2(in[0], 0), dup2(out[1], 1), close(in[1]), close(out[0]);
            execl(argv[2], argv[2], NULL);
            _exit(1);
        }
        close(in[0]), close(out[1]);
        fi = fdopen(in[1], "w"), fo = fdopen(out[0], "r");
    }
    c = mmap(0, 192 << 20, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    c->ram = mmap(0, RAM, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    c->ramsize = RAM, c->eng_ipa = 1ull << 39;
    u64 *pt = (u64 *)c->ram; // as in check_interp.c
    pt[0] = 0x1003, pt[512 + 8] = 0x2003, pt[1024] = 0x200083, pt[1024 + 128] = 0x400083;
    data = c->ram + 0x200000, code = c->ram + 0x400000;
    cpu_reset(c), c->cr0 |= CR0_PG;
    c->cr4 |= 1 << 18, c->xcr0 = 7;
    interp_avx = 1;
    forms();
    int total = nform * PER, ran = 0;
    u32 *sum = calloc(total + 2, 4), *want = calloc(total + 2, 4);
    sum[0] = total;
    if (!rec) {
        FILE *f = fopen(file, "rb");
        if (!f || fread(want, 4, total + 2, f) != (size_t)total + 1 || want[0] != (u32)total)
            return printf("AVX: %s is not for these %d cases; record it again\n", file, total), 1;
        fclose(f);
    }
    static u8 init[DATA_SZ], cb[PER][16];
    static State st[PER];
    static Insn ins[PER];
    static u32 len[PER];
    for (int k = 0; k < nform; k++) {
        for (int j = 0; j < DATA_SZ / 16; j++) rxmm((Xmm *)init + j);
        u32 n = 0;
        for (int j = 0; j < PER; j++) {
            rstate(&st[n]);
            for (int x = 0; x < 16; x++) rxmm(&st[n].yh[x]);
            memset(cb[n], 0, 16);
            int l = 0;
            for (int tr = 0; !l && tr < 4; tr++) l = enc(cb[n], k, (j + tr) & 1);
            if (!l) return printf("AVX: no encoding for map %d prefix %d opcode %02x\n", form[k].map, form[k].pp, form[k].o), 1;
            len[n] = x86_decode(&ins[n], cb[n], 15);
            for (int x = 0; x < 16; x++)
                if (PROTECTED >> x & 1 && x != 12) st[n].r[x] &= ~31ull;
            if (ins[n].opc >= 0x590 && ins[n].opc <= 0x593) // indices that stay in the data
                for (int x = 0; x < 4; x++) {
                    Xmm *y = x < 2 ? &st[n].x[ins[n].index] : &st[n].yh[ins[n].index];
                    s64 a = (s64)rn(512) - 256, b = (s64)rn(512) - 256;
                    if (ins[n].opc & 1) y->q[x & 1] = a;
                    else y->d[(x & 1) * 2] = a, y->d[(x & 1) * 2 + 1] = b;
                }
            int op = ins[n].opc;
            if ((op == 0x545 || op == 0x547) && form[k].w) { // Rosetta looks at 32 bits of the 64-bit counts
                Xmm *half[2] = {&st[n].x[ins[n].rm], &st[n].yh[ins[n].rm]};
                u8 *at = init + (st[n].r[ins[n].base & 15] + ins[n].disp - DATA_VA);
                for (int x = 0; x < 4; x++)
                    if (ins[n].mem) memset(at + x * 8 + 4, 0, 4);
                    else half[x >> 1]->d[(x & 1) * 2 + 1] = 0;
            }
            if (op == 0x517 || op == 0x50e || op == 0x50f) st[n].fl = 0x202; // Rosetta leaves the flags that these clear
            n++;
        }
        if (live) {
            fwrite(&n, 4, 1, fi);
            for (u32 j = 0; j < n; j++) fwrite(&st[j], sizeof(State), 1, fi), fwrite(&len[j], 4, 1, fi), fwrite(cb[j], 16, 1, fi);
            fwrite(init, DATA_SZ, 1, fi), fflush(fi);
        }
        for (u32 j = 0; j < n; j++, ran++) {
            State g, w;
            u64 h = 0, hw = 0;
            memcpy(data, init, DATA_SZ);
            int exc = step(cb[j], &st[j], c->cr0);
            for (int x = 0; x < DATA_SZ / 8; x++) h = (h ^ ((u64 *)data)[x]) * 0x100000001b3ull + (h >> 29);
            memcpy(g.r, c->r, 128), memcpy(g.x, c->x, 256), memcpy(g.yh, c->yh, 256);
            u32 fl = get_rflags(c) & STATUS, mine = digest(&g, fl, h), ref = want[ran + 1];
            if (live) {
                if (!fread(&w, sizeof w, 1, fo) || !fread(&hw, 8, 1, fo))
                    return printf("AVX: the oracle died at map %d prefix %d opcode %02x\n", form[k].map, form[k].pp, form[k].o), 1;
                ref = digest(&w, w.fl & STATUS, hw);
                if (!rec && ref != want[ran + 1]) printf("AVX case %d: the recorded answer is not Rosetta's\n", ran), bad++;
                sum[ran + 1] = ref;
            }
            if (exc || mine != ref) {
                if (bad++ < 25) {
                    printf("MISMATCH AVX opc %x l%d w%d reg %d vvvv %d rm %d%s imm %llx:", ins[j].opc, form[k].l, form[k].w, ins[j].reg, ins[j].sub, ins[j].rm, ins[j].mem ? " mem" : "", ins[j].imm);
                    for (u32 x = 0; x < len[j]; x++) printf(" %02x", cb[j][x]);
                    printf("%s\n", exc ? " [exception]" : "");
                    if (live) {
                        if (h != hw) printf("  memory differs\n");
                        if (fl != (w.fl & STATUS)) printf("  flags %x want %llx\n", fl, w.fl & STATUS);
                        for (int x = 0; x < 16; x++) {
                            if (g.r[x] != w.r[x]) printf("  r%d %llx want %llx\n", x, g.r[x], w.r[x]);
                            if (memcmp(&g.yh[x], &w.yh[x], 16)) printf("  upper half of %d %016llx:%016llx want %016llx:%016llx\n", x, g.yh[x].q[1], g.yh[x].q[0], w.yh[x].q[1], w.yh[x].q[0]);
                            if (memcmp(&g.x[x], &w.x[x], 16)) printf("  x%d %016llx:%016llx want %016llx:%016llx\n", x, g.x[x].q[1], g.x[x].q[0], w.x[x].q[1], w.x[x].q[0]);
                        }
                    }
                }
            }
        }
    }
    if (rec && !bad) {
        FILE *f = fopen(file, "wb");
        if (!f || fwrite(sum, 4, total + 1, f) != (size_t)total + 1 || fclose(f)) return perror(file), 1;
    }
    bad += fixed();
    printf("AVX against %s answers: %d encodings, %d instructions, %d mismatches\n", rec ? "new" : live ? "Rosetta's and the recorded" : "the recorded", nform, ran, bad);
    return bad != 0;
}
