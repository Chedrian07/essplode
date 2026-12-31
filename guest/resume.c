// SPDX-License-Identifier: GPL-3.0-only
#include "guest.h"

static volatile u64 progress;
static unsigned char area[2][832] __attribute__((aligned(64)));
static int avx(void) {
    unsigned a = 1, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return c >> 26 & 1;
}
void start(void) {
    u64 start = rdtsc(), hash = 0x123456789abcdef0ull;
    wrmsr(0x200, 0x12340006);
    __asm__ volatile("mov %0,%%cr8" :: "r"(2ull));
    if (avx()) { // whole YMM registers and XCR0 come back too
        __asm__ volatile("mov %%cr4,%%rax\n or $0x40000,%%rax\n mov %%rax,%%cr4\n xor %%ecx,%%ecx\n xor %%edx,%%edx\n mov $7,%%eax\n xsetbv" ::: "rax", "rcx", "rdx");
        for (int k = 0; k < 256; k++) area[0][160 + k] = k * 7 + 1, area[0][576 + k] = k * 5 + 3;
        area[0][512] = 6, area[0][24] = 0x80, area[0][25] = 0x3f;
        __asm__ volatile("xrstor %0" :: "m"(area[0]), "a"(6), "d"(0));
    }
    puts_("running\n");
    // The host checkpoints during the loop. A cold boot repeats the marker. The TSC runs at
    // 1 GHz: the half-way pause is 5 s and the deadline 20 s, so a checkpoint cycle on a loaded
    // Mac (each restore's load time counts, by design) still fits, while the 25 s the snapshot
    // sits on disk in check_resume.py does not if RDTSC ever leaks that time.
    for (u64 i = 1; i <= 1000000; i++) {
        hash = hash * 33 + i;
        progress = hash;
        if (i == 500000)
            while (rdtsc() - start < 5000000000ull)
                __asm__ volatile("pause");
    }
    if (rdtsc() - start > 20000000000ull || rdmsr(0x200) != 0x12340006)
        quit(9);
    if (avx()) {
        __asm__ volatile("xsave %0" : "+m"(area[1]) : "a"(6), "d"(0));
        for (int k = 24; k < 832; k++)
            if ((k < 28 || (k >= 160 && k < 416) || k >= 576) && area[0][k] != area[1][k]) quit(11);
    }
    u64 priority;
    __asm__ volatile("mov %%cr8,%0" : "=r"(priority));
    if (priority != 2) quit(10);
    hex(progress);
    putch('\n');
    quit(0);
}
