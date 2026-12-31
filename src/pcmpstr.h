// SPDX-License-Identifier: GPL-3.0-only
// Shared by the interpreter and the freestanding VM runtime. Keep the latter self-contained.
#pragma once
#include "cpu.h"

static inline __attribute__((always_inline)) int strlenx(Xmm a, int w, int implicit, u64 len, int wide) {
    int n = 16 >> w;
    if (implicit) {
        int j = 0;
        while (j < n && (w ? a.w[j] : a.b[j])) j++;
        return j;
    }
    if (!wide) len = (s32)len;
    if ((s64)len < 0) len = -len;
    return len < n ? len : n;
}
static inline __attribute__((always_inline)) int pcmp_mask(Xmm a, Xmm b, int u, int l, int h) {
    int w = u & 1, n = 16 >> w, mask = 0;
    int x[16], y[16];
    for (int j = 0; j < n; j++) {
        x[j] = w ? (u & 2 ? (s16)a.w[j] : a.w[j]) : (u & 2 ? (s8)a.b[j] : a.b[j]);
        y[j] = w ? (u & 2 ? (s16)b.w[j] : b.w[j]) : (u & 2 ? (s8)b.b[j] : b.b[j]);
    }
    for (int j = 0; j < n; j++) {
        int hit = 0;
        switch (u >> 2 & 3) {
        case 0: for (int k = 0; j < h && k < l; k++) hit |= x[k] == y[j]; break;
        case 1: for (int k = 1; j < h && k < l; k += 2) hit |= x[k-1] <= y[j] && y[j] <= x[k]; break;
        case 2: hit = j < l ? j < h && x[j] == y[j] : j >= h; break;
        case 3:
            hit = 1;
            for (int k = 0; k < l && j+k < n; k++) hit &= j+k < h && x[k] == y[j+k];
            break;
        }
        mask |= hit << j;
    }
    if (u & 16) mask ^= (1 << (u & 32 ? h : n)) - 1;
    return mask;
}

static inline __attribute__((always_inline)) int pcmp_index(int mask, int u, int n) {
    return !mask ? n : u & 64 ? 31 - __builtin_clz(mask) : __builtin_ctz(mask);
}
