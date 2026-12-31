// SPDX-License-Identifier: GPL-3.0-only
// A busy guest loop for the CPU limit test.
#include "guest.h"
static volatile u64 sink;
void start(void) {
    u64 x = 1;
    for (u64 i = 0; i < 1000000000ull; i++)
        __asm__ volatile("addq $1, %0" : "+r"(x) :: "cc");
    sink = x;
    quit(0);
}
