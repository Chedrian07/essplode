// SPDX-License-Identifier: GPL-3.0-only
// Copying, filling and reading memory in blocks of 4 KiB, 32 KiB, 256 KiB and 4 MiB: MB/s, under superfast (-t: without x86 memory order).
#include "../guest/guest.h"
static u8 mem[24 << 20] __attribute__((aligned(4096)));
static u64 now(void) { return rdtsc(); } // superfast's TSC counts nanoseconds
static void movsb(u8 *d, const u8 *s, u64 n) { __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); }
static void stosb(u8 *d, const u8 *s, u64 n) { (void)s; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(7) : "memory"); }
static void sse(u8 *d, const u8 *s, u64 n) {
    for (u64 i = 0; i < n; i += 64)
        __asm__ volatile("movups (%0),%%xmm0\n movups 16(%0),%%xmm1\n movups 32(%0),%%xmm2\n movups 48(%0),%%xmm3\n"
                         "movups %%xmm0,(%1)\n movups %%xmm1,16(%1)\n movups %%xmm2,32(%1)\n movups %%xmm3,48(%1)" ::"r"(s + i), "r"(d + i) : "xmm0", "xmm1", "xmm2", "xmm3", "memory");
}
static void regs(u8 *d, const u8 *s, u64 n) {
    for (u64 i = 0; i < n; i += 32)
        __asm__ volatile("mov (%0),%%rax\n mov 8(%0),%%rcx\n mov 16(%0),%%rdx\n mov 24(%0),%%r8\n mov %%rax,(%1)\n mov %%rcx,8(%1)\n mov %%rdx,16(%1)\n mov %%r8,24(%1)" ::"r"(s + i), "r"(d + i) : "rax", "rcx", "rdx", "r8", "memory");
}
static void rd(u8 *d, const u8 *s, u64 n) {
    (void)d;
    for (u64 i = 0; i < n; i += 64)
        __asm__ volatile("movups (%0),%%xmm0\n movups 16(%0),%%xmm1\n movups 32(%0),%%xmm2\n movups 48(%0),%%xmm3" ::"r"(s + i) : "xmm0", "xmm1", "xmm2", "xmm3");
}
static const struct { const char *n; void (*f)(u8 *, const u8 *, u64); u32 off; } T[] = {
    {"rep movsb", movsb, 0}, {"rep movsb, source +2048", movsb, 2048}, {"rep movsb, source +8", movsb, 8}, {"rep stosb", stosb, 0}, {"sse copy", sse, 0}, {"64-bit copy", regs, 0}, {"sse read", rd, 0}};
static u8 stack[1 << 16] __attribute__((aligned(16)));
void start(void) { __asm__ volatile("mov %0,%%rsp\n jmp _kmain" ::"r"(stack + sizeof stack - 8)); }
void kmain(void) {
    for (u32 i = 0; i < sizeof mem; i += 64) mem[i] = i;
    for (u32 k = 0; k < sizeof T / sizeof *T; k++) {
        puts_(T[k].n), puts_(":");
        for (u32 n = 4096; n <= 4 << 20; n *= n == 4096 ? 8 : n == 32768 ? 8 : 16) {
            u64 t = now(), b = 0, e;
            do { for (int r = 0; r < (n < 1 << 20 ? 64 : 1); r++) T[k].f(mem + (12 << 20), mem + T[k].off, n), b += n; } while ((e = now() - t) < 15000000);
            puts_(" "), dec(b * 1000 / e);
        }
        puts_("\n");
    }
    quit(0);
}
