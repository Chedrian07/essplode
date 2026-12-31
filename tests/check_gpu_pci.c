// SPDX-License-Identifier: GPL-3.0-only
// Drive the real Q35 configuration ports, BARs and poll hook.
#include "../src/gpu.h"
#include "../src/q35.h"
#include "../src/hda.h"
#include "../guest/tri.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../src/net.h"
#include "../src/xhci.h"
void xhci_reset(CPU *c) {}
void xhci_mmio(u32 o, void *b, int n, int wr) {}
void xhci_poll(void) {}
static int tablet_moves, tools_moves, tools_ready;
void xhci_pointer(int x, int y, int w, int h, int buttons, int wheel) {
    assert(x == 100 && y == 200 && w == 640 && h == 480 && buttons == -1 && !wheel);
    tablet_moves++;
}
void xhci_save(Snap *s) {}
int xhci_load(Snap *s) { return 0; }
int pc_hpet;
int battery_enabled(void) { return 0; }
void battery_init(void) {}
int battery_io(u32 port, int n, int wr, u64 *v) { (void)port, (void)n, (void)wr, (void)v; return 0; }
void guest_native(int w, int h) {}
int guest_follows(void) { return 0; }
int guest_tools_connected(void) { return 0; }
int guest_software_cursor(void) { return 0; }
void guest_pos(int x, int y) { assert(x == 100 && y == 200); tools_moves++; }
int guest_pos_ok(void) { return tools_ready; }
int guest_pos_busy(void) { return 0; }
int guest_cursor_hot(int *x, int *y) { return 0; }
void guest_pos_off(int misses) {}
u64 host_ns(void) { return 0; }
void render_init(CPU *c) {}
void render_reg(u32 o, u32 v) {}
void render_screen(u8 *p, u32 w, u32 h, u32 k) {}
void render_vsync(void) {}
int render_irq(void) { return 0; }
void render_stats(void) {}
void net_init(CPU *c, u8 *pci, int gsi) {}
void net_reset(void) {}
int net_link(int up) { (void)up; return 0; }
void net_config(void) {}
int net_82573(void) { return 0; }
void net_poll(void) {}
int net_mmio(int bar, u32 r, void *b, int n, int write) { return 0; }
int net_mmio_fast(int bar, u32 r, u64 *v, int n, int write) { return 0; }
u32 net_io(u32 off, int write, u32 v) { return 0; }

static CPU cpu;
CPU *cpus[MAXCPU] = {&cpu};
int ncpu = 1;
static int line[24], messages, locked, drops, writes;
static u32 address, data;
static GpuFrame *job;
static void check(CPU *c, u64 a, int n) {
    assert(locked && c == &cpu && n == 4 && (a == 0x1080 || a == 0x1100 || a == 0x1180));
    writes++;
}
void (*mmu_on_write)(CPU *, u64, int) = check;
void (*mmu_written)(void);
void pc_irq(int k, int on) { line[k] = on; }
void pc_msi(u64 a, u32 v) { messages++, address = a, data = v; }
void pc_kick(void) {}
void pc_lock(void) { assert(!locked); locked = 1; }
void pc_unlock(void) { assert(locked); locked = 0; }
int pc_trylock(void) { if (locked) return 0; locked = 1; return 1; }
void pc_tryunlock(void) { assert(locked); locked = 0; }
int pc_mmio_fast(CPU *c, u64 a, u64 *v, int n, int wr) { return 0; }
int pc_mmio(CPU *c, u64 a, void *b, int n, int wr) { return 0; }
int pc_io(CPU *c, u32 port, int n, int wr, u64 *v) { return 0; }
void pc_cmos(int r, int v) {}
void pc_reset(void) { abort(); }
void hv_map(CPU *c, u64 pa, u64 size, int kind) {}
void jit_remap(void) {}
void audio_start(void) {}
int hda_xp, hda_mic, hda_vista;
void hda_reset(CPU *c) {}
void hda_poll(void) {}
void hda_mmio(u32 o, void *b, int n, int wr) {}
void metal_submit(GpuFrame *f) { assert(locked); job = f; }
void metal_publish(void *image, int show) { if (image && !show) drops++; }

static u32 cfg(int dev, int r, int wr, u32 x) {
    cpu.io(&cpu, 0xcf8, 4, 1, 0x80000000 | dev << 11 | r);
    return cpu.io(&cpu, 0xcfc, 4, wr, x);
}
static u32 rd(int r) { return cfg(2, r, 0, 0); }
static void wr(int r, u32 v) { cfg(2, r, 1, v); }
static u32 bar = 0xc0000000;
static u32 get(u32 r) {
    u32 v = 0;
    assert(cpu.mmio(&cpu, bar+r, &v, 4, 0));
    return v;
}
static void put(u32 r, u32 v) { assert(cpu.mmio(&cpu, bar+r, &v, 4, 1)); }
static void missing(u32 a) {
    u32 v;
    assert(!cpu.mmio(&cpu, a, &v, 4, 0));
}
static void poll(void) { pc_lock(), q35_poll(), pc_unlock(); }
static u32 *p;
static void start(void) {
    put(0x18, 2);
    memset(p, 0, 4096);
    put(0x10, 4096), put(0x18, 1);
    assert(get(0x1c) == 1);
    p[0] = triangle(p + 1024, 0, 0, 1);
    put(0x20, 6);
    assert(get(0x1c) == 2 && p[32] == 6 && !p[64]);
}
static void prt(int gpu, int audio) {
    int count = 8 + 4 * (gpu + audio);
    cpu.io(&cpu, 0x510, 2, 1, 0x21);
    u8 tables[8192];
    for (int i = 0; i < sizeof tables; i++) tables[i] = cpu.io(&cpu, 0x511, 1, 0, 0);
    int found = 0;
    for (int i = 0; i + 256 < sizeof tables; i++)
        if (!memcmp(tables+i, "_PRT", 4)) {
            assert(tables[i+8] == count);
            for (int j = 0; j < count; j++) {
                u8 *a = tables + i + 9 + 15*j;
                if (a[8] == 2) assert(a[14] == 20), found++;
                if (a[8] == 0x1b) assert(a[14] == (count == 16 ? 21 : 20));
            }
        }
    assert(found == 4 * gpu);
}
// Exercise the routing boundary with a real Q35 scanout and stubbed backends.
static void test_point(void) {
    setenv("SF_TABLET", "1", 1);
    q35_reset();
    cfg(1, 0x10, 1, 0xf8000000);
    cfg(1, 0x18, 1, 0xfc000000);
    cfg(1, 4, 1, 7);
    u16 mode[] = {640, 480, 32, 1};
    for (int i = 0; i < 4; i++)
        assert(cpu.mmio(&cpu, 0xfc000502 + 2*i, &mode[i], 2, 1));
    q35_point(100, 200);
    q35_point(-1, 0);
    assert(tablet_moves == 1 && !tools_moves);
    tools_ready = 1;
    q35_point(100, 200);
    assert(tablet_moves == 1 && tools_moves == 1);
}
int main(int argc, char **argv) {
    char path[] = "build/gpu-rom.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && !ftruncate(fd, 16384));
    close(fd);
    cpu.ramsize = 64 << 20;
    cpu.ram = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(cpu.ram != MAP_FAILED);
    p = (u32 *)(cpu.ram + 4096);
    Q35 m = {.code = path, .audio = argc == 1 || !strcmp(argv[1], "audio"), .gpu = argc == 1 || !strcmp(argv[1], "gpu")};
    q35_init(&cpu, &m);
    unlink(path);
    prt(m.gpu, m.audio);
    if (m.audio) hda_irq(1);
    if (!m.gpu) {
        assert(rd(0) == ~0u && line[20] == m.audio);
        if (!m.audio) test_point();
        puts("Q35 without SF3D OK");
        return 0;
    }
    assert(line[21] == m.audio && !line[20]);
    assert(rd(0) == 0x33445346 && rd(8) == 0x03800001 && rd(0x2c) == rd(0));
    assert((rd(4) & 0x100000) && rd(0x34) == 0x80 && rd(0x80) == 5 && (rd(0x3c) & 0xff00) == 256);
    wr(0x10, ~0u), wr(0x14, ~0u);
    assert(rd(0x10) == 0xfffff000 && rd(0x14) == 0);
    wr(0x10, bar), missing(bar);
    wr(4, 2);
    assert(get(0) == 0x44334653 && get(12) == 1);
    put(0x18, 1);
    assert(get(0x24) == 1);
    wr(4, 6);
    cfg(0x1f, 0x200 | 0x24, 1, bar);
    cfg(0x1f, 0x200 | 4, 1, 2);
    assert(get(0) != 0x44334653);
    cfg(0x1f, 0x200 | 4, 1, 0);
    wr(0x10, 0x100000), missing(0x100000);
    wr(0x10, 0xfec00000), missing(0xfec00000);
    wr(0x10, bar);
    start();
    wr(0x10, bar + 4096), missing(bar);
    bar += 4096;
    wr(4, 4), missing(bar);
    gpu_complete(job, job, 0x12345678), poll();
    wr(4, 6);
    assert(p[64] == 6 && p[96] == 0x12345678 && get(0x2c) == 1 && !line[20]);
    put(0x30, 3);
    assert(line[20] && (rd(4) & 0x80000));
    wr(4, 0x406);
    assert(!line[20]);
    wr(4, 6);
    assert(line[20]);
    wr(0x84, 0xfee00003), wr(0x88, 0xff000051), wr(0x80, 1 << 16);
    assert(!line[20] && messages == 1 && address == 0xfee00000 && data == 0x51);
    wr(0x80, 1 << 16), wr(0x88, 0x51), put(0x30, 3), put(0x2c, 2);
    assert(messages == 1);
    wr(0x88, 0x52);
    assert(messages == 2 && data == 0x52);
    put(0x2c, 1), put(0x20, 6);
    assert(messages == 3 && get(0x24) == 2 && get(0x2c) == 2);
    wr(0x80, 0);
    assert(line[20]);
    put(0x2c, 2);
    assert(!line[20]);
    start();
    int n = writes;
    wr(4, 2);
    gpu_complete(job, job, 0), poll();
    assert(!get(0x1c) && !get(0x10) && drops == 1 && !p[64] && writes == n);
    wr(4, 6), start();
    q35_reset();
    gpu_complete(job, job, 0), poll();
    assert(!rd(0x10) && drops == 2 && !p[64] && writes == n + 1);
    puts("SF3D PCI, INTx, MSI and reset OK");
    return 0;
}
