// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../src/gpu.h"
#include "../src/pc.h"
#include "../guest/tri.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static u8 ram[GPU_BYTES + 8192] __attribute__((aligned(4096)));
static CPU cpu = {.ram = ram, .ramsize = sizeof ram};
static u32 *header = (u32 *)(ram + 4096), *ring = (u32 *)(ram + 8192);
static u8 *upload = ram + 0x6000;
static u64 base = 4096;
static int writes, written, level;
static void before(CPU *c, u64 a, int n) {
    assert(c == &cpu && n == 4 && writes == written);
    assert(a == base + 0x80 || a == base + 0x100 || a == base + 0x180);
    writes++;
}
static void after(void) { written++; }
void (*mmu_on_write)(CPU *, u64, int) = before;
void (*mmu_written)(void) = after;
void gpu_irq(int on) { level = on; }
void pc_kick(void) {}
static void wr(u32 r, u32 v) { gpu_mmio(r, &v, 4, 1, 1); }
static u32 rd(u32 r) { u32 v; gpu_mmio(r, &v, 4, 0, 1); return v; }
static void setup(u64 a) {
    base = a;
    wr(0x10, a), wr(0x14, a >> 32), wr(0x18, 1);
}
static void reset(void) {
    wr(0x18, 2);
    memset(header, 0, 4096);
    setup(4096);
    assert(rd(0x1c) == 1 && !rd(0x24) && !rd(0x2c) && !level);
}
static void kick(u32 prod) {
    __atomic_store_n(header, prod, __ATOMIC_RELEASE);
    wr(0x20, prod);
}
