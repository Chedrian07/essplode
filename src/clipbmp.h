// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"
// A guest BMP is parsed by NSImage only if this says it is well-formed enough:
// the header fields that size its allocations and pixel rows are all bounded
// against the bytes actually received.
static inline int clipbmp_ok(const u8 *p, int len) {
    if (!p || len < 54 || p[0] != 'B' || p[1] != 'M')
        return 0;
    u32 off = p[10] | p[11] << 8 | p[12] << 16 | (u32)p[13] << 24;
    u32 bisize = p[14] | p[15] << 8 | p[16] << 16 | (u32)p[17] << 24;
    s32 w = (s32)(p[18] | p[19] << 8 | p[20] << 16 | (u32)p[21] << 24);
    s32 hraw = (s32)(p[22] | p[23] << 8 | p[24] << 16 | (u32)p[25] << 24);
    u32 planes = p[26] | p[27] << 8, bpp = p[28] | p[29] << 8;
    u32 comp = p[30] | p[31] << 8 | p[32] << 16 | (u32)p[33] << 24;
    if (bisize < 40 || (u64)off < 14 + (u64)bisize || (u64)off > (u64)(u32)len)
        return 0;
    if (planes != 1 || (comp && comp != 3))
        return 0;
    if (!(bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32))
        return 0;
    if (w <= 0 || !hraw)
        return 0;
    u64 uw = (u64)w, uh = hraw < 0 ? (u64)(-(s64)hraw) : (u64)hraw;
    if (uw > 16384 || uh > 16384 || uw * uh > 33554432)
        return 0;
    if (((uw * bpp + 31) / 32 * 4) * uh > (u64)len - off)
        return 0;
    return 1;
}
