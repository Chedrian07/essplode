// SPDX-License-Identifier: GPL-3.0-only
// Random 32- and 16-bit instructions, and MMX, run one at a time in compatibility mode. Prints a hash of the results for
// each kind of instruction: this machine and QEMU must print the same. With TRACE_KIND defined, prints every case of it.
#include "guest.h"
void *memset(void *d, int c, unsigned long n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memcpy(void *d, const void *s, unsigned long n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
#ifndef N
#define N 200
#endif
#ifndef TRACE_KIND
#define TRACE_KIND -1
#endif
typedef struct { u64 ax, cx, dx, bx, sp, bp, si, di, rip, fl, cs, vec, err; u16 seg[6]; } Regs; // seg: es cs ss ds fs gs
Regs in, out;
u8 fxin[512] __attribute__((aligned(16))), fxout[512] __attribute__((aligned(16)));
u64 host_sp;
static u8 ist[8192] __attribute__((aligned(16)));
__asm__(".text\n"
        ".macro STUB v, e\n .p2align 4\n .if \\e == 0\n push $0\n .endif\n push $\\v\n jmp common\n .endm\n"
        ".p2align 4\n_stubs:\n"
        " STUB 0,0\n STUB 1,0\n STUB 2,0\n STUB 3,0\n STUB 4,0\n STUB 5,0\n STUB 6,0\n STUB 7,0\n STUB 8,1\n STUB 9,0\n STUB 10,1\n STUB 11,1\n STUB 12,1\n STUB 13,1\n STUB 14,1\n STUB 15,0\n STUB 16,0\n STUB 17,1\n STUB 18,0\n STUB 19,0\n"
        ".p2align 4\n"
        "common: mov %rax,_out(%rip)\n mov %rcx,_out+8(%rip)\n mov %rdx,_out+16(%rip)\n mov %rbx,_out+24(%rip)\n mov %rbp,_out+40(%rip)\n mov %rsi,_out+48(%rip)\n mov %rdi,_out+56(%rip)\n"
        " pop %rax\n mov %rax,_out+88(%rip)\n pop %rax\n mov %rax,_out+96(%rip)\n pop %rax\n mov %rax,_out+64(%rip)\n pop %rax\n mov %rax,_out+80(%rip)\n pop %rax\n mov %rax,_out+72(%rip)\n pop %rax\n mov %rax,_out+32(%rip)\n pop %rax\n mov %ax,_out+108(%rip)\n"
        " mov %es,%ax\n mov %ax,_out+104(%rip)\n mov %ds,%ax\n mov %ax,_out+110(%rip)\n mov %fs,%ax\n mov %ax,_out+112(%rip)\n mov %gs,%ax\n mov %ax,_out+114(%rip)\n"
        " fxsave _fxout(%rip)\n cld\n mov $0x10,%eax\n mov %eax,%ds\n mov %eax,%es\n mov %eax,%ss\n"
        " mov _host_sp(%rip),%rsp\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n ret\n"
        ".p2align 4\n_run: push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n mov %rsp,_host_sp(%rip)\n fxrstor _fxin(%rip)\n"
        " mov _in+104(%rip),%ax\n mov %ax,%es\n mov _in+110(%rip),%ax\n mov %ax,%ds\n mov _in+112(%rip),%ax\n mov %ax,%fs\n mov _in+114(%rip),%ax\n mov %ax,%gs\n"
        " movzwl _in+108(%rip),%eax\n push %rax\n push _in+32(%rip)\n push _in+72(%rip)\n push _in+80(%rip)\n push _in+64(%rip)\n"
        " mov _in(%rip),%rax\n mov _in+8(%rip),%rcx\n mov _in+16(%rip),%rdx\n mov _in+24(%rip),%rbx\n mov _in+40(%rip),%rbp\n mov _in+48(%rip),%rsi\n mov _in+56(%rip),%rdi\n iretq\n");
extern char stubs[];
void run(void);
static u64 gdt[16] __attribute__((aligned(16)));
static struct { u16 o0, sel; u8 ist, type; u16 o1; u32 o2, z; } idt[256] __attribute__((aligned(16)));
static struct __attribute__((packed)) { u32 z; u64 rsp[3], z1, ist[7], z2; u16 z3, iomap; } tss;
static struct __attribute__((packed)) { u16 l; u64 b; } ptr;
#define MEM 0x4000
static u8 code[0x10000] __attribute__((aligned(4096))), data[MEM * 4] __attribute__((aligned(4096))), base[MEM] __attribute__((aligned(4096)));
enum { C32 = 0x18, C16 = 0x20, D = 0x28, S16 = 0x30, F = 0x38, TSS = 0x40 };
static u64 desc(u64 b, u32 lim, int acc, int fl) { return (lim & 0xffff) | (b & 0xffffff) << 16 | (u64)acc << 40 | (u64)(lim >> 16 & 15) << 48 | (u64)fl << 52 | (b >> 24 & 255) << 56; }

static u64 rs = 88172645463325252ull;
static u64 rnd(void) { rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17; return rs * 0x2545F4914F6CDD1Dull >> 3 ^ rs >> 40; }
static u32 rn(u32 n) { return rnd() % n; }
static u32 rval(void) {
    static const u32 k[] = {0, 1, ~0u, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0x100, 0x10000, 2, 8, 31, 32, 9, 0x99, 0x9a, 0x0a};
    switch (rn(4)) { case 0: return k[rn(21)]; case 1: return rn(256); case 2: return rn(65536); }
    return rnd();
}
enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, OF = 0x800, ALL = 0x8d5 };
enum { RM = 1, I8 = 2, IZ = 4, MEMO = 8, REGO = 16, PLUS = 32, ADDR = 64, REL8 = 128, RELZ = 256, SELC = 512, SELD = 1024, SHIFT = 2048, CNT = 4096, MMX = 8192, MEM0 = 1 << 14, FAR = 1 << 15, SEGR = 1 << 16, I16 = 1 << 17, NO66 = 1 << 18, SMALL = 1 << 19, DIVI = 1 << 20, REP = 1 << 21, CTL = 1 << 22 };
typedef struct { u16 op; signed char ext; int k; u16 undef; } T;
#define ALU(o, u) {o, -1, RM, u}, {o + 1, -1, RM, u}, {o + 2, -1, RM, u}, {o + 3, -1, RM, u}, {o + 4, -1, I8, u}, {o + 5, -1, IZ, u}
static const T t[] = {
    ALU(0x00, 0), ALU(0x08, AF), ALU(0x10, 0), ALU(0x18, 0), ALU(0x20, AF), ALU(0x28, 0), ALU(0x30, AF), ALU(0x38, 0),
    {0x80, -1, RM | I8, AF}, {0x81, -1, RM | IZ, AF}, {0x82, -1, RM | I8, AF}, {0x83, -1, RM | I8, AF},
    {0x40, -1, PLUS, 0}, {0x48, -1, PLUS, 0}, {0x50, -1, PLUS, 0}, {0x58, -1, PLUS, 0}, {0x60, -1, 0, 0}, {0x61, -1, 0, 0},
    {0x62, -1, RM | MEMO, 0}, {0x63, -1, RM | NO66, 0}, {0x68, -1, IZ, 0}, {0x69, -1, RM | IZ, SF | ZF | AF | PF}, {0x6a, -1, I8, 0}, {0x6b, -1, RM | I8, SF | ZF | AF | PF},
    {0x70, -1, PLUS | REL8 | CTL, 0}, {0x78, -1, PLUS | REL8 | CTL, 0}, {0x84, -1, RM, AF}, {0x85, -1, RM, AF}, {0x86, -1, RM, 0}, {0x87, -1, RM, 0}, {0x88, -1, RM, 0}, {0x89, -1, RM, 0}, {0x8a, -1, RM, 0}, {0x8b, -1, RM, 0},
    {0x8c, -1, RM | SEGR, 0}, {0x8d, -1, RM | MEMO, 0}, {0x8f, 0, RM, 0}, {0x90, -1, PLUS, 0}, {0x98, -1, 0, 0}, {0x99, -1, 0, 0}, {0x9a, -1, FAR | CTL, 0}, {0x9c, -1, 0, 0}, {0x9d, -1, 0, 0}, {0x9e, -1, 0, 0}, {0x9f, -1, 0, 0},
    {0xa0, -1, ADDR, 0}, {0xa1, -1, ADDR, 0}, {0xa2, -1, ADDR, 0}, {0xa3, -1, ADDR, 0}, {0xa4, -1, REP, 0}, {0xa5, -1, REP, 0}, {0xa6, -1, REP, 0}, {0xa7, -1, REP, 0}, {0xa8, -1, I8, AF}, {0xa9, -1, IZ, AF}, {0xaa, -1, REP, 0}, {0xab, -1, REP, 0}, {0xac, -1, REP, 0}, {0xad, -1, REP, 0}, {0xae, -1, REP, 0}, {0xaf, -1, REP, 0},
    {0xb0, -1, PLUS | I8, 0}, {0xb8, -1, PLUS | IZ, 0}, {0xc0, -1, RM | I8 | SHIFT, 0}, {0xc1, -1, RM | I8 | SHIFT, 0}, {0xd0, -1, RM | SHIFT, 0}, {0xd1, -1, RM | SHIFT, 0}, {0xd2, -1, RM | SHIFT, 0}, {0xd3, -1, RM | SHIFT, 0},
    {0xc2, -1, I16 | SMALL | SELC | CTL, 0}, {0xc3, -1, SELC | CTL, 0}, {0xc4, -1, RM | MEMO | SELD, 0}, {0xc5, -1, RM | MEMO | SELD, 0}, {0xc6, 0, RM | I8, 0}, {0xc7, 0, RM | IZ, 0}, {0xc8, -1, I16 | SMALL, 0}, {0xc9, -1, 0, 0}, {0xca, -1, I16 | SMALL | SELC | CTL, 0}, {0xcb, -1, SELC | CTL, 0},
    {0xcc, -1, CTL, 0}, {0xce, -1, CTL, 0}, {0xd4, -1, I8, OF | AF | CF}, {0xd5, -1, I8, OF | AF | CF}, {0xd7, -1, 0, 0}, {0x27, -1, 0, OF}, {0x2f, -1, 0, OF}, {0x37, -1, 0, OF | SF | ZF | PF}, {0x3f, -1, 0, OF | SF | ZF | PF},
    {0xe0, -1, REL8 | CTL, 0}, {0xe1, -1, REL8 | CTL, 0}, {0xe2, -1, REL8 | CTL, 0}, {0xe3, -1, REL8 | CTL, 0}, {0xe8, -1, RELZ | CTL, 0}, {0xe9, -1, RELZ | CTL, 0}, {0xea, -1, FAR | CTL, 0}, {0xeb, -1, REL8 | CTL, 0},
    {0xf5, -1, 0, 0}, {0xf8, -1, 0, 0}, {0xf9, -1, 0, 0}, {0xfc, -1, 0, 0}, {0xfd, -1, 0, 0},
    {0xf6, 0, RM | I8, AF}, {0xf7, 0, RM | IZ, AF}, {0xf6, 2, RM, 0}, {0xf7, 2, RM, 0}, {0xf6, 3, RM, 0}, {0xf7, 3, RM, 0}, {0xf6, 4, RM, SF | ZF | AF | PF}, {0xf7, 4, RM, SF | ZF | AF | PF}, {0xf6, 5, RM, SF | ZF | AF | PF}, {0xf7, 5, RM, SF | ZF | AF | PF}, {0xf6, 6, RM, ALL}, {0xf7, 6, RM, ALL}, {0xf6, 7, RM, ALL}, {0xf7, 7, RM, ALL},
    {0xfe, 0, RM, 0}, {0xff, 0, RM, 0}, {0xfe, 1, RM, 0}, {0xff, 1, RM, 0}, {0xff, 2, RM | MEMO | SELC | CTL, 0}, {0xff, 3, RM | MEMO | SELC | CTL, 0}, {0xff, 4, RM | MEMO | SELC | CTL, 0}, {0xff, 5, RM | MEMO | SELC | CTL, 0}, {0xff, 6, RM, 0},
    {0x06, -1, 0, 0}, {0x0e, -1, 0, 0}, {0x16, -1, 0, 0}, {0x1e, -1, 0, 0}, {0x1a0, -1, 0, 0}, {0x1a8, -1, 0, 0}, {0x07, -1, SELD, 0}, {0x1f, -1, SELD, 0}, {0x1a1, -1, SELD, 0}, {0x1a9, -1, SELD, 0}, {0x1b4, -1, RM | MEMO | SELD, 0}, {0x1b5, -1, RM | MEMO | SELD, 0},
    {0x102, -1, RM, 0}, {0x103, -1, RM, 0}, {0x100, 4, RM, 0}, {0x100, 5, RM, 0}, {0x140, -1, PLUS | RM, 0}, {0x148, -1, PLUS | RM, 0}, {0x180, -1, PLUS | RELZ | CTL, 0}, {0x188, -1, PLUS | RELZ | CTL, 0}, {0x190, -1, PLUS | RM, 0}, {0x198, -1, PLUS | RM, 0},
    {0x1a3, -1, RM | REGO, OF | SF | AF | PF}, {0x1ab, -1, RM | REGO, OF | SF | AF | PF}, {0x1b3, -1, RM | REGO, OF | SF | AF | PF}, {0x1bb, -1, RM | REGO, OF | SF | AF | PF}, {0x1ba, 4, RM | I8, OF | SF | AF | PF}, {0x1ba, 5, RM | I8, OF | SF | AF | PF}, {0x1ba, 6, RM | I8, OF | SF | AF | PF}, {0x1ba, 7, RM | I8, OF | SF | AF | PF},
    {0x1a4, -1, RM | I8 | SHIFT, 0}, {0x1ac, -1, RM | I8 | SHIFT, 0}, {0x1a5, -1, RM | SHIFT, 0}, {0x1ad, -1, RM | SHIFT, 0}, {0x1af, -1, RM, SF | ZF | AF | PF}, {0x1b0, -1, RM, 0}, {0x1b1, -1, RM, 0}, {0x1b6, -1, RM, 0}, {0x1b7, -1, RM, 0}, {0x1be, -1, RM, 0}, {0x1bf, -1, RM, 0}, {0x1bc, -1, RM, CF | OF | SF | AF | PF}, {0x1bd, -1, RM, CF | OF | SF | AF | PF}, {0x1c0, -1, RM, 0}, {0x1c1, -1, RM, 0}, {0x1c7, 1, RM | MEMO | NO66, 0}, {0x1c8, -1, PLUS | NO66, 0},
#define M(o) {0x100 | o, -1, RM | MMX | NO66, 0}
#define MI(o, e, f) {0x100 | o, e, RM | I8 | MMX | NO66 | f, 0}
    M(0x60), M(0x61), M(0x62), M(0x63), M(0x64), M(0x65), M(0x66), M(0x67), M(0x68), M(0x69), M(0x6a), M(0x6b), M(0x6e), M(0x6f), MI(0x70, -1, 0), MI(0x71, 2, REGO), MI(0x71, 4, REGO), MI(0x71, 6, REGO), MI(0x72, 2, REGO), MI(0x72, 4, REGO), MI(0x72, 6, REGO), MI(0x73, 2, REGO), MI(0x73, 6, REGO),
    M(0x74), M(0x75), M(0x76), {0x177, -1, MMX | NO66, 0}, M(0x7e), M(0x7f), MI(0xc4, -1, 0), MI(0xc5, -1, REGO), M(0xd1), M(0xd2), M(0xd3), M(0xd4), M(0xd5), {0x1d7, -1, RM | REGO | MMX | NO66, 0}, M(0xd8), M(0xd9), M(0xda), M(0xdb), M(0xdc), M(0xdd), M(0xde), M(0xdf), M(0xe0), M(0xe1), M(0xe2), M(0xe3), M(0xe4), M(0xe5), {0x1e7, -1, RM | MEMO | MMX | NO66, 0}, M(0xe8), M(0xe9), M(0xea), M(0xeb), M(0xec), M(0xed), M(0xee), M(0xef),
    M(0xf1), M(0xf2), M(0xf3), M(0xf4), M(0xf5), M(0xf6), {0x1f7, -1, RM | REGO | MMX | NO66, 0}, M(0xf8), M(0xf9), M(0xfa), M(0xfb), M(0xfc), M(0xfd), M(0xfe),
};
static u8 *q;
static void put(u32 v, int n) { while (n--) *q++ = v, v >>= 8; }
static u64 h;
static void mix(u64 v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }

static void one(int kind, int trace) {
    const T *x = &t[kind];
    int k = x->k, wide = rn(2), o66 = !(k & NO66) && rn(3) == 0, a67 = rn(4) == 0, o32 = wide ^ o66, a32 = wide ^ a67;
    if (k & CTL && wide)
        o66 = 0, o32 = 1; // a 16-bit IP in 32-bit code: processors differ in what they truncate
    int seg = rn(5), cnt = -1;
    memset(code + 0x7f80, 0xcc, 0x120);
    in = (Regs){.ax = rval(), .cx = rval(), .dx = rval(), .bx = 0x400 + rn(256), .bp = 0x400 + rn(256), .si = 0x400 + rn(256), .di = 0x400 + rn(256), .sp = 0x3800 + rn(16) * 4};
    u32 mode = k & REP ? rn(3) : 0;
    if (k & REP || x->op == 0xe0 || x->op == 0xe1 || x->op == 0xe2 || x->op == 0xe3)
        in.cx = rn(4) ? rn(9) : 0;
    if (x->op == 0xd7)
        in.ax &= ~0xff00ull;
    for (int i = 0; i < 6; i++)
        in.seg[i] = D;
    in.seg[4] = in.seg[5] = F;
    if (!wide && rn(2))
        in.seg[2] = S16, in.sp |= rnd() << 16 & 0xffff0000; // a 16-bit stack
    in.cs = wide ? C32 : C16, in.rip = 0x8000;
    in.fl = (rnd() & ALL) | 2 | (rn(4) == 0 ? 0x400 : 0);
    for (int i = 0; i < 128; i++)
        *(u64 *)(base + 0x400 + rn(MEM - 0x400) / 8 * 8) = rnd();
    memcpy(data, base, MEM);
    memset(data + MEM, 0, 256);
    if (k & (SELC | SELD)) { // offset and selector, at either size
        u16 s = k & SELC ? in.cs : D;
        int half = x->op == 0x1ff ? 0 : 2 * o32;
        for (u32 i = 0x380; i < MEM; i += 2)
            *(u16 *)(data + i) = s;
        (void)half;
        if (k & SELC && o32) { // the offset's upper half must be 0: S 0 S 0
            for (u32 i = 0x380; i < MEM; i += 4)
                *(u32 *)(data + i) = s;
            in.bx &= ~3, in.bp &= ~3, in.si &= ~3, in.di &= ~3;
        }
        code[C32] = code[C16] = 0xcc;
    }
    if (x->op == 0xc9)
        in.bp |= x->op ? 0 : 0;
    for (int i = 0; i < 512; i++)
        fxin[i] = 0;
    *(u16 *)fxin = 0x37f, *(u32 *)(fxin + 24) = 0x1f80;
    if (k & MMX) {
        fxin[4] = 0xff;
        for (int i = 0; i < 8; i++)
            *(u64 *)(fxin + 32 + i * 16) = rn(3) ? rnd() ^ rnd() << 40 : rn(70), *(u16 *)(fxin + 40 + i * 16) = 0xffff;
    }
    q = code + 0x8000;
    if (seg == 1 && !(k & CTL)) put(0x64, 1);
    if (seg == 2 && !(k & CTL)) put(0x26, 1);
    if (seg == 3 && !(k & CTL)) put(0x36, 1);
    if (o66) put(0x66, 1);
    if (a67) put(0x67, 1);
    if (mode) put(mode == 1 ? 0xf3 : 0xf2, 1);
    if (x->op >> 8) put(0x0f, 1);
    put((x->op & 255) + (k & PLUS ? rn(8) : 0), 1);
    if (k & RM) {
        int reg = x->ext >= 0 ? x->ext : k & SEGR ? rn(6) : rn(8);
        if (k & REGO || (!(k & MEMO) && rn(2))) {
            int r = rn(8);
            if (x->op == 0x8f && r == 4) r = 0;
            put(0xc0 | reg << 3 | r, 1);
            if ((x->op == 0x102 || x->op == 0x103 || x->op == 0x100) && rn(4)) // a selector that means something
                *(r == 0 ? &in.ax : r == 1 ? &in.cx : r == 2 ? &in.dx : r == 3 ? &in.bx : r == 4 ? &in.sp : r == 5 ? &in.bp : r == 6 ? &in.si : &in.di) = (rnd() << 16 & 0xffff0000) | (rn(10) << 3 | (rn(4) ? 0 : rn(4)));
        } else if (a32) {
            static const u8 b[] = {3, 5, 6, 7};
            int m = 1 + (rn(3) == 0), f = rn(5);
            if (f == 0)
                put(reg << 3 | 5, 1), put(0x400 + rn(0x300) * 4, 4); // disp32
            else if (f == 1) {
                put(m << 6 | reg << 3 | 4, 1), put(rn(4) << 6 | b[rn(4)] << 3 | b[rn(4)], 1);
                put(k & SELC ? 0 : m == 1 ? rn(128) : rn(0x300), m == 1 ? 1 : 4);
            } else if (f == 2)
                put(reg << 3 | 4, 1), put(0 << 6 | b[rn(4)] << 3 | 5, 1), put(k & SELC ? 0 : rn(0x300), 4);
            else
                put(m << 6 | reg << 3 | b[rn(4)], 1), put(k & SELC ? 0 : m == 1 ? rn(128) : rn(0x300), m == 1 ? 1 : 4);
        } else {
            int m = rn(3), r = rn(8);
            put(m << 6 | reg << 3 | r, 1);
            if (m == 0 && r == 6) put(0x400 + rn(0x300) * 4, 2);
            if (m == 1) put(k & SELC ? 0 : rn(128), 1);
            if (m == 2) put(k & SELC ? 0 : rn(0x300), 2);
        }
    }
    if (k & ADDR) put(0x400 + rn(0x2000), a32 ? 4 : 2);
    int rel = rn(2) ? rn(100) : -20 - (int)rn(90);
    if (k & REL8) put(rel, 1);
    if (k & RELZ) put(rel, o32 ? 4 : 2);
    if (k & FAR) put(0x8010 + rn(64), o32 ? 4 : 2), put(in.cs, 2);
    if (k & I16) put(rn(64) * 4, 2);
    if (x->op == 0xc8) put(rn(8), 1);
    int im = 0;
    if (k & I8) im = rn(2) ? rn(256) : rn(34), put(im, 1);
    if (k & IZ) put(rval(), o32 ? 4 : 2);
    int len = q - code - 0x8000;
    u32 undef = x->undef;
    if (k & SHIFT) {
        int c = k & I8 ? im & 31 : x->op == 0xd0 || x->op == 0xd1 ? 1 : in.cx & 31, sub = -1, dbl = x->op >> 8;
        u8 *m = code + 0x8000;
        while (*m == 0x64 || *m == 0x26 || *m == 0x36 || *m == 0x66 || *m == 0x67) m++;
        sub = m[1] >> 3 & 7;
        int bits = dbl ? (o32 ? 32 : 16) : x->op & 1 ? (o32 ? 32 : 16) : 8;
        if (c && dbl) {
            undef = AF | (c > 1 ? OF : 0);
            if (c > bits) { // everything is undefined
                h = h * 3 + 1;
                return;
            }
        } else if (c)
            undef = (sub >= 4 ? AF : 0) | (c > 1 ? OF : 0) | (c >= bits && sub >= 4 ? CF : 0);
    }
    if (x->op == 0xd4 && !im) undef = ALL;
    out = (Regs){0};
    run();
    if ((x->op == 0xf6 || x->op == 0xf7 || x->op == 0xd4) && out.vec == 0) undef = ALL;
    u32 m32 = ~0u;
    if ((x->op == 0x1bc || x->op == 0x1bd) && out.fl & ZF) { h = h * 3 + 1; return; } // the destination is undefined
    if (x->op == 0x9c || x->op == 0x9d) undef |= 0;
    out.fl &= ~(u64)undef & 0xcd5;
    out.sp &= ~0u;
    u64 save = h;
    h = 1;
    mix(out.ax & m32), mix(out.cx & m32), mix(out.dx & m32), mix(out.bx & m32), mix(out.sp & m32), mix(out.bp & m32), mix(out.si & m32), mix(out.di & m32);
    mix(out.rip & m32), mix(out.fl), mix(out.cs), mix(out.vec), mix(out.err);
    for (int i = 0; i < 6; i++)
        if (i != 1) mix(out.seg[i]);
    u64 hm = h;
    h = 1;
    for (int i = 0; i < (MEM + 256) / 8; i++)
        mix(((u64 *)data)[i]);
    u64 hd = h;
    h = 1;
    if (k & MMX) {
        mix(*(u16 *)(fxout + 2) & 0x3800), mix(fxout[4]);
        for (int i = 0; i < 8; i++) mix(*(u64 *)(fxout + 32 + i * 16)), mix(*(u16 *)(fxout + 40 + i * 16));
    }
    u64 hx = h;
    if (trace) {
        puts_(wide ? "32:" : "16:");
        for (int i = 0; i < len; i++) putch(' '), putch("0123456789abcdef"[code[0x8000 + i] >> 4]), putch("0123456789abcdef"[code[0x8000 + i] & 15]);
        puts_(" | in");
        for (int i = 0; i < 8; i++) putch(' '), hex((&in.ax)[i]);
        puts_(" fl "), hex(in.fl & 0xcd5), puts_(in.seg[2] == S16 ? " ss16" : ""), puts_(" | out");
        for (int i = 0; i < 8; i++) putch(' '), hex((&out.ax)[i] & m32);
        puts_(" rip "), hex(out.rip), puts_(" fl "), hex(out.fl), puts_(" cs "), hex(out.cs), puts_(" vec "), dec(out.vec), putch('/'), hex(out.err), puts_(" seg");
        for (int i = 0; i < 6; i++) putch(' '), hex(out.seg[i]);
        puts_(" mem "), hex(hd), puts_(" mmx "), hex(hx);
        if (k & MMX) for (int i = 0; i < 8; i++) putch(' '), hex(*(u64 *)(fxout + 32 + i * 16));
        putch('\n');
    }
    h = save;
    mix(hm), mix(hd), mix(hx);
}
void start(void) {
    gdt[1] = desc(0, 0xfffff, 0x9b, 0xa), gdt[2] = desc(0, 0xfffff, 0x93, 0xc);
    gdt[C32 / 8] = desc((u64)code, 0xfffff, 0x9b, 0xc), gdt[C16 / 8] = desc((u64)code, 0xfffff, 0x9b, 0x8);
    gdt[D / 8] = desc((u64)data, 0xfffff, 0x93, 0xc), gdt[S16 / 8] = desc((u64)data, 0xfffff, 0x93, 0x8), gdt[F / 8] = desc((u64)data + 64, 0xfffff, 0x93, 0xc);
    u64 b = (u64)&tss;
    gdt[8] = desc(b, sizeof tss - 1, 0x89, 0), gdt[9] = b >> 32;
    tss.ist[0] = (u64)(ist + sizeof ist), tss.iomap = sizeof tss;
    for (int i = 0; i < 20; i++) {
        u64 a = (u64)stubs + i * 16;
        idt[i].o0 = a, idt[i].sel = 8, idt[i].ist = 1, idt[i].type = 0x8e, idt[i].o1 = a >> 16, idt[i].o2 = a >> 32;
    }
    ptr.l = sizeof gdt - 1, ptr.b = (u64)gdt;
    __asm__ volatile("lgdt %0\n push $8\n lea 1f(%%rip),%%rax\n push %%rax\n lretq\n1: mov $16,%%eax\n mov %%eax,%%ds\n mov %%eax,%%es\n mov %%eax,%%ss\n ltr %w1" ::"m"(ptr), "r"(TSS) : "rax", "memory");
    ptr.l = sizeof idt - 1, ptr.b = (u64)idt;
    __asm__ volatile("lidt %0" ::"m"(ptr));
    memset(code, 0xcc, sizeof code);
    for (int i = 0; i < MEM / 8; i++) ((u64 *)base)[i] = rnd();
    for (int i = 0; i < (int)(sizeof t / sizeof *t); i++) {
        rs = 88172645463325252ull + i * 0x9E3779B97F4A7C15ull;
        h = 1;
        for (int j = 0; j < N; j++) one(i, i == TRACE_KIND);
        dec(i), puts_(" op "), hex(t[i].op), puts_("/"), t[i].ext < 0 ? putch('r') : dec(t[i].ext), putch(' '), hex(h), putch('\n');
    }
    quit(0);
}
