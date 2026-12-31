// SPDX-License-Identifier: GPL-3.0-only
// Decoder fuzz: random 15-byte streams in 16/32/64-bit mode must not read past the buffer or crash.
#include "../src/cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

int main(void) {
    u64 seed = 0x9e3779b97f4a7c15ull, rng = seed, n = 0;
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    u8 *mem = mmap(0, pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED || mprotect(mem + pg, pg, PROT_NONE))
        return perror("mmap"), 1;
    u8 *buf = mem + pg - 15;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        if (!(n & 0x3fff)) {
            clock_gettime(CLOCK_MONOTONIC, &t);
            if (t.tv_sec - t0.tv_sec >= 10)
                break;
        }
        for (int k = 0; k < 15; k++) {
            rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
            buf[k] = (u8)(rng >> 24);
        }
        static const int modes[3] = {2, 4, 8};
        Insn ins;
        int l = x86_decode_mode(&ins, buf, 15, modes[n % 3]);
        if (l == 0 || l < -1 || l > 15 || (l > 0 && ins.len != l)) {
            fprintf(stderr, "bad decode: mode %d len %d ins.len %d at %llu\n", modes[n % 3], l, ins.len, (unsigned long long)n);
            return 1;
        }
        n++;
    }
    printf("decoder fuzz: %llu cases, no overruns\n", (unsigned long long)n);
    return 0;
}
