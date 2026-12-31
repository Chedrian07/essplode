// SPDX-License-Identifier: GPL-3.0-only
// build/superfast -g -w build/tri.x86
#include "guest.h"
#include "tri.h"

static volatile u32 *const bar = (void *)0x30001000, *const region = (void *)0x01000000;
static void fence(void) { __asm__ volatile("mfence" ::: "memory"); }
static void fail(void) {
    puts_("SF3D status "), hex(bar[7]), puts_(" error "), hex(bar[9]), puts_(" slot "), hex(bar[10]), putch('\n');
    quit(1);
}
void start(void) {
    if (bar[0] != 0x44334653 || bar[1] != 0x10000 || (bar[2] & 15) != 15 || bar[13] != 0x15000)
        fail();
    bar[6] = 2;
    for (int k = 0; k < 4096 / 4; k++)
        region[k] = 0;
    fence();
    bar[4] = 0x01000000, bar[5] = 0, bar[6] = 1;
    if (bar[7] != 1) fail();
    u32 head = 0;
    int i = 0, step = 1, read_pixel = 0;
    for (;;) {
        u64 start = rdtsc();
        head = triangle(region + 1024, head, i, read_pixel);
        fence();
        region[0] = head;
        fence();
        bar[8] = head;
        while (__atomic_load_n(region + 64, __ATOMIC_ACQUIRE) != head) {
            if (rdtsc() - start > 5000000000ull || bar[7] == 3) fail();
            __asm__ volatile("pause");
        }
        fence();
        if (region[32] != head || region[96] != (read_pixel ? 0xff201008 : 0)) fail();
        if (i == 5 && !read_pixel && head == 30) {
            puts_("SF3D first 30 packets OK\n");
            read_pixel = bar[2] >> 29 & 1;
        }
        if (i == 5) step = -1;
        if (!i) step = 1;
        i += step;
        while (rdtsc() - start < 1000000000 / 60)
            __asm__ volatile("pause");
    }
}
