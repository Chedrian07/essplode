// SPDX-License-Identifier: GPL-3.0-only
// Reference packets, shared with native replay. The counter is allowed to wrap.
#pragma once
static u32 bits(float x) { u32 v; __builtin_memcpy(&v, &x, 4); return v; }
static u32 triangle(volatile u32 *ring, u32 head, int i, int read_pixel) {
    float d = (i - 2) * .125f;
    const u32 slots[][16] = {
        {1, 0xff201008},
        {4, bits(d-.5f), bits(-.5f), 0xff0000ff, bits(d+.5f), bits(-.5f), 0xff00ff00, bits(d), bits(.5f), 0xffff0000},
        {4, bits(-1), bits(-1), ~0u, bits(-.9f), bits(-1), ~0u, bits(-1), bits(-.9f), ~0u},
        {2}, {30, 0, 0}, {3}
    };
    for (int k = 0; k < 6; k++) {
        if (k == 4 && !read_pixel) continue;
        for (int j = 0; j < 16; j++)
            ring[(head & 255) * 16 + j] = slots[k][j];
        head++;
    }
    return head;
}
