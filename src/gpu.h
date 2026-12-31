// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"
#include "snap.h"

enum { GPU_W = 640, GPU_H = 480, GPU_BYTES = 0x15000, GPU_OPS = 0x3fffffff };
typedef struct { float x, y, z, u, v; u32 color; } GpuVertex;
typedef struct { u32 x, y, w, h; } GpuRect;
typedef struct { u32 off, w, h; } GpuTexture;
typedef struct {
    GpuRect view, clip;
    float m[6];
    u32 tint, blend, cull, front, mask, depth, write, mode, vb, ib, tex, filter, address;
} GpuState;
typedef struct { GpuState state; u32 first, count; } GpuDraw;
typedef struct {
    u32 clear, read, x, y, ndraw, nvert;
    GpuTexture tex[17];
    GpuDraw draw[256];
    GpuVertex vert[65536];
    u8 upload[65536];
} GpuFrame;

int gpu_decode(GpuFrame *f, const u32 slots[][16], u32 n, u32 *bad);
void gpu_reset(CPU *c, int pci);
void gpu_mmio(u32 off, void *b, int n, int wr, int master);
void gpu_poll(void);
void gpu_irq(int on); // Q35
int gpu_pending(void);
void gpu_save(Snap *s);
void gpu_load(Snap *s);

void metal_submit(GpuFrame *f);
void gpu_complete(GpuFrame *f, void *image, u32 pixel); // from the render worker; nil image on failure
void metal_publish(void *image, int show); // consumes one retained image
int metal_snapshot(u8 *bgra);
#ifdef __OBJC__
@protocol MTLTexture;
@class CAMetalLayer;
id<MTLTexture> metal_latest(void);
void metal_display(CAMetalLayer *layer, id<MTLTexture> image);
#endif
