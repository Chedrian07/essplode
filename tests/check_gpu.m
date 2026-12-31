// SPDX-License-Identifier: GPL-3.0-only
// No AppKit, layer or drawable. Exercise the same doorbell, worker and completion path as the guest.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "gpu_test.h"
#include <math.h>
#include <unistd.h>

static u8 pixels[GPU_W * GPU_H * 4];
static u32 head;
static void replay(u32 next) {
    kick(next);
    for (int i = 0; rd(0x1c) == 2 && i < 10000; i++) {
        usleep(1000);
        gpu_poll();
    }
    if (rd(0x1c) != 1 || header[32] != next || header[64] != next) {
        fprintf(stderr, "SF3D status %u error %u slot %u\n", rd(0x1c), rd(0x24), rd(0x28));
        exit(1);
    }
    head = next;
    assert(metal_snapshot(pixels));
}
static void check(int x, int y, u32 rgba, int tolerance) {
    u8 *p = pixels + 4 * (y * GPU_W + x);
    for (int k = 0; k < 4; k++) {
        int v = p[k == 3 ? 3 : 2-k], want = rgba >> (8*k) & 255;
        if (abs(v - want) > tolerance) {
            fprintf(stderr, "frame ending at %u (%d,%d): got %02x%02x%02x%02x expected %08x\n",
                    head, x, y, p[3], p[0], p[1], p[2], rgba);
            exit(1);
        }
    }
}
static void triangles(void) {
    reset();
    head = 0;
    for (int i = 0; i < 12; i++) {
        int k = i % 6, x = 320 + (k-2)*40;
        replay(triangle(ring, head, k, i >= 6));
        assert(header[96] == (i < 6 ? 0 : 0xff201008));
        check(0, 0, 0xff201008, 0);
        check(4, 475, ~0u, 0);
        check(4, 4, 0xff201008, 0);
        check(x, 240, 0xff804040, 2);
        check(x, 156, 0xffd91313, 2);
        check(x-100, 330, 0xff1f21bf, 2);
        check(x+100, 330, 0xff1fc020, 2);
        check(x-135, 240, 0xff201008, 0);
    }
}
static void batch(const u32 slots[][16], int n) {
    u32 next = head;
    for (int i = 0; i < n; i++, next++)
        memcpy(ring + (next & 255)*16, slots[i], 64);
    replay(next);
}
static void state(void) {
    u32 l = bits(-1), r = bits(1), h = bits(.5f);
    u32 slots[][16] = {
        {1, 0xff000000}, {27}, {5, 0, 0, 320, 240}, {6, 0, 0, 160, 240},
        {7, h, 0, 0, r, 0, 0}, {8, 0xff0000ff}, {10, 2}, {11, 0}, {25, l, r, r, l, 0, ~0u},
        {28}, {12, 2}, {9, 2}, {25, l, r, r, l, 0, 0xff004000},
        {29}, {9, 1}, {25, l, r, r, l, 0, 0x80800000}, {2}, {30, 120, 120}, {3}
    };
    batch(slots, sizeof slots / 64);
    check(120, 120, 0xff80207f, 1);
    check(40, 120, 0xff802000, 1);
    check(240, 120, 0xff802000, 1);
    check(120, 300, 0xff802000, 1);
    assert((header[96] & 255) >= 126 && (header[96] & 255) <= 128);
    u32 sprite[][16] = {
        {1}, {17, 1, 0, 2, 2}, {20, 1}, {21, 1}, {22, 1},
        {26, l, r, r, l, 0, ~0u, h, h, h, h}, {2}, {3}
    };
    memcpy(upload, (u32[]){0xff0000ff, 0xff00ff00, 0xffff0000, ~0u}, 16);
    batch(sprite, sizeof sprite / 64);
    check(320, 240, 0xff808080, 1);
    GpuVertex v[] = {{-1,1,0,0,0,~0u}, {-1,-1,0,0,0,~0u}, {1,1,0,0,0,~0u}, {1,-1,0,0,0,~0u}};
    memcpy(upload, v, sizeof v);
    u32 strip[][16] = {{1}, {15,16,0,4}, {18,16}, {14,1}, {23,0,4}, {14,2}, {23,0,2}, {2}, {3}};
    batch(strip, sizeof strip / 64);
    check(10, 10, ~0u, 0);
    check(630, 470, ~0u, 0);
}
static void cube(float angle) {
    static const u8 faces[6][4] = {{0,2,3,1}, {0,4,6,2}, {1,3,7,5}, {0,1,5,4}, {2,6,7,3}, {4,5,7,6}};
    GpuVertex v[24];
    u16 indices[36];
    float a = cosf(angle), b = sinf(angle), c = cosf(angle*.6f), d = sinf(angle*.6f);
    for (int i = 0; i < 6; i++) {
        for (int j = 0; j < 4; j++) {
            int k = faces[i][j];
            float x = k & 1 ? .5f : -.5f, y = k & 2 ? -.5f : .5f, z = k & 4 ? .5f : -.5f;
            float t = z*a - x*b;
            v[i*4+j] = (GpuVertex){x*a + z*b, (y*c - t*d)*4/3, .5f + (t*c + y*d)*.5f,
                                   j >= 2, j == 1 || j == 2, i == 5 ? 0xff000000 : ~0u};
        }
        for (int j = 0; j < 6; j++)
            indices[i*6+j] = i*4 + (int[]){0,1,2,0,2,3}[j];
    }
    memcpy(upload, v, sizeof v);
    memcpy(upload + 576, indices, sizeof indices);
    memcpy(upload + 648, (u32[]){0xff0000ff, 0xff00ff00, 0xffff0000, ~0u}, 16);
    u32 slots[][16] = {
        {1, 0xff201008}, {15,1,0,24}, {16,1,576,36}, {17,1,648,2,2}, {18,1}, {19,1}, {20,1},
        {13,1,1}, {24,0,36}, {2}, {30,240,160}, {3}
    };
    batch(slots, sizeof slots / 64);
    check(0, 0, 0xff201008, 0);
    check(240, 160, header[96], 0);
    if (!angle) {
        assert(header[96] == 0xff0000ff);
        check(400, 160, 0xff00ff00, 0);
        check(240, 320, 0xffff0000, 0);
        check(400, 320, ~0u, 0);
    }
}
int main(void) {
    @autoreleasepool {
        if (!MTLCreateSystemDefaultDevice()) {
            fprintf(stderr, "SKIP: no Metal device visible for offscreen SF3D replay\n");
            return 77;
        }
        gpu_reset(&cpu, 0);
        triangles(), state();
        for (int i = 0; i < 36; i++) cube(i * .17f);
        kick(head);
        assert(rd(0x24) == 2);
        reset();
        head = 0;
        assert(!metal_latest());
        cube(0);
        puts("SF3D offscreen Metal pixels and reset OK");
    }
    return 0;
}
