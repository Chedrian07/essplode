// SPDX-License-Identifier: GPL-3.0-only
// make build/check_hda && build/check_hda
#include "../src/hda.h"
#include "../src/pc.h"
#include "../src/snap.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static u8 ram[65536];
static CPU c = {.ram = ram, .ramsize = sizeof ram};
static u64 ns;
static int line, kicks;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void hda_irq(int on) { line = on; }
void pc_kick(void) { kicks++; }
void pc_lock(void) {}
void pc_unlock(void) {}
u64 host_ns(void) { return ns; }

static u32 rd(int a, int n) {
    u32 v = 0;
    hda_mmio(a, &v, n, 0);
    return v;
}
static void wr(int a, int n, u64 v) { hda_mmio(a, &v, n, 1); }
static u32 command(u32 v) {
    u8 wp = rd(0x48, 2) + 1;
    memcpy(ram + 0x1000 + wp * 4, &v, 4);
    wr(0x48, 2, wp);
    assert(rd(0x4a, 2) == wp && rd(0x58, 2) == wp);
    assert(line && rd(0x24, 4) == 0xc0000000 && rd(0x5d, 1) == 1);
    wr(0x5d, 1, 1);
    assert(!line);
    u64 reply;
    memcpy(&reply, ram + 0x2000 + wp * 8, 8);
    assert(!(reply >> 32));
    return reply;
}
static void enumerate_bus(void) {
    hda_reset(&c);
    assert(rd(0, 4) == 0x01001101);
    wr(8, 4, 1);
    assert(rd(14, 2) == 1);
    wr(14, 2, 1);
    ns += 1000000;
    assert(rd(0x30, 4) == 24000);
    ns += 1000000;
    assert(rd(0x2030, 4) == 48000);
    wr(0x60, 4, 0xf0000);
    wr(0x68, 2, 1);
    assert(rd(0x68, 2) == 2 && rd(0x64, 4) == (hda_xp ? 0x11d41983 : 0x1af40001));
    wr(0x68, 2, 2);
    assert(!rd(0x68, 2));
    wr(0x40, 8, 0x1000);
    wr(0x50, 8, 0x2000);
    wr(0x4a, 2, 0x8000);
    assert(rd(0x4a, 2) == 0x8000); // HDA 1.0a 3.3.21: CORBRPRST reads back 1 until cleared
    wr(0x4a, 2, 0);
    assert(rd(0x4a, 2) == 0);
    wr(0x58, 2, 0x8000);
    wr(0x5a, 2, 2);
    wr(0x5c, 1, 3);
    wr(0x4c, 1, 2);
    wr(0x20, 4, 0xc0000003);
}
static void enumerate(void) {
    enumerate_bus();
    u32 batch[] = {0xf0004, 0x1f0005};
    memcpy(ram + 0x1004, batch, sizeof batch);
    wr(0x48, 2, 2);
    assert(line && rd(0x58, 2) == 2 && rd(0x4a, 2) == 2);
    u64 replies[2];
    memcpy(replies, ram + 0x2008, sizeof replies);
    assert(replies[0] == 0x10001 && replies[1] == 1);
    wr(0x5d, 1, 1);
    wr(0x5a, 2, 1);
    for (int k = 0; k < 260; k++) assert(command(0xf0004) == 0x10001);
    assert(command(0x1f0005) == 1 && command(0x1f0004) == 0x20002);
    assert(command(0x1f000a) == 0x20040 && command(0x1f000b) == 1);
    assert(command(0x2f0009) == 0x1d && command(0x1f0012) == 0x80034040);
    assert(command(0x3f0009) == 0x400101 && command(0x3f000c) == 16);
    assert(command(0x3f1c00) == 0x01014110 && command(0x3f0200) == 2);
    // Generic HDA parser follows the pin's connection list to the DAC.
    assert(command(0x3f000e) == 1 && command(0x2f000a) == 0x20040);
    assert(command(0x2f000b) == 1 && command(0x2f0012) == 0x80034040);
    command(0x170503);
    assert(command(0x1f0500) == 0x33);
    command(0x170500);
    assert(command(0x1f0500) == 0);
    command(0x270610);
    command(0x370740);
    command(0x23b040);
    assert(command(0x2ba000) == 64);
}
enum { IN = 128, OUT = 160, SIZE = 4096 };
static s16 wave[SIZE / 2], sink[HDA_FRAMES * 2];
static void run(int d, int fmt) {
    int addr = d == OUT ? 0x5000 : 0x9000, list = d == OUT ? 0x3000 : 0x3100;
    struct { u64 pa; u32 len, flags; } bd[] = {{addr, 1024, 1}, {addr + 8192, SIZE - 1024, 0}};
    memcpy(ram + list, bd, sizeof bd);
    if (d == OUT) {
        memcpy(ram + addr, wave, 1024);
        memcpy(ram + addr + 8192, wave + 512, SIZE - 1024);
        command(0x220000 | fmt);
    }
    wr(d, 1, 1);
    assert(rd(d, 1) == 1 && !rd(d + 4, 4));
    wr(d, 1, 0);
    wr(d + 24, 8, list);
    wr(d + 8, 4, SIZE);
    wr(d + 12, 2, 1);
    wr(d + 18, 2, fmt);
    wr(d + 2, 1, 16);
    wr(d, 1, 6);
    assert(rd(d + 3, 1) == 32);
}
static void consume(void) {
    ns += 5000000;
    hda_render(sink);
    hda_poll();
}
static void check(int d, u32 pos) {
    u32 mem;
    memcpy(&mem, ram + 0x4000 + (d == OUT ? 8 : 0), 4);
    assert(rd(d + 4, 4) == pos && rd(0x2004 + d, 4) == pos && mem == pos);
}
static u32 iverb(u32 v) { // immediate codec command, without CORB/RIRB
    wr(0x60, 4, v);
    wr(0x68, 1, 1);
    return rd(0x64, 4);
}
static struct { int off, n; u64 v; } sregs[] = {{0x00, 4}, {0x08, 4}, {0x0c, 2}, {0x0e, 2}, {0x20, 4}, {0x24, 4},
                                                {0x40, 8}, {0x48, 2}, {0x4a, 2}, {0x4c, 1}, {0x4d, 1}, {0x4e, 1},
                                                {0x50, 8}, {0x58, 2}, {0x5a, 2}, {0x5c, 1}, {0x5d, 1}, {0x5e, 1},
                                                {0x70, 8},
                                                {128, 1}, {130, 1}, {131, 1}, {132, 4}, {136, 4}, {140, 2}, {146, 2}, {152, 8},
                                                {160, 1}, {162, 1}, {163, 1}, {164, 4}, {168, 4}, {172, 2}, {178, 2}, {184, 8}};
static void snap_capture(void) {
    for (size_t i = 0; i < sizeof sregs / sizeof sregs[0]; i++) {
        u64 v = 0;
        hda_mmio(sregs[i].off, &v, sregs[i].n, 0);
        sregs[i].v = v;
    }
}
static void snap_check_regs(void) {
    for (size_t i = 0; i < sizeof sregs / sizeof sregs[0]; i++) {
        u64 v = 0;
        hda_mmio(sregs[i].off, &v, sregs[i].n, 0);
        assert(v == sregs[i].v);
    }
}
static void write_snap(char *p) {
    int fd = mkstemp(p);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(p);
    assert(s);
    snap_clock = host_ns();
    hda_save(s);
    assert(!snap_close(s));
}
static void read_snap(char *p) {
    Snap *s = snap_open(p);
    assert(s);
    snap_clock = host_ns();
    hda_load(s);
    assert(!snap_close(s));
}
typedef struct {
    u32 index, off, phase;
    s16 prev[2], cur[2];
} StreamSnap;
typedef struct { u64 due, generation; s16 data[2 * HDA_FRAMES]; } BlockSnap;
typedef struct { u64 wal, ticks, done, generation, st[4]; u32 head, tail, responses, pad; } HdaSnapState;
static Snap *bad_snap(char *p) {
    int fd = mkstemp(p);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(p);
    assert(s);
    return s;
}
static void load_bad(char *p) {
    Snap *s = snap_open(p);
    assert(s);
    snap_clock = host_ns();
    hda_load(s);
    assert(!snap_close(s));
    unlink(p);
}
static void test_hostile(void) {
    char p[] = "/tmp/check_hdaXXXXXX";
    StreamSnap st[2];
    u8 full[192];
    struct { u64 pa; u32 len, flags; } bd = {0x5000, 4096, 0};
    memcpy(ram + 0x3000, &bd, sizeof bd);
    // wild stream phase and BDL index: folded, then a normal tick reads descriptor 0 and stays in buf
    memset(full, 0, sizeof full);
    full[OUT] = 6;
    *(u16 *)(full + OUT + 18) = 0x11;
    *(u32 *)(full + OUT + 8) = 4096;
    *(u16 *)(full + OUT + 12) = 0;
    *(u64 *)(full + OUT + 24) = 0x3000;
    memset(st, 0, sizeof st);
    st[1].phase = 0x7fffffffu, st[1].index = 0xffffffffu;
    Snap *s = bad_snap(p);
    snap_put(s, "hda.regs", full, sizeof full);
    snap_put(s, "hda.stream", st, sizeof st);
    assert(!snap_close(s));
    load_bad(p);
    hda_render(sink);
    hda_poll();
    assert(!(rd(OUT + 3, 1) & 16));
    u32 pos = rd(OUT + 4, 4);
    assert(pos > 0 && pos <= 4 * (HDA_FRAMES + 1));
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    // hostile offset and a maximum BDL count: rejected by the descriptor read, no memory touched
    memset(full, 0, sizeof full);
    full[OUT] = 6;
    *(u16 *)(full + OUT + 18) = 0x11;
    *(u32 *)(full + OUT + 8) = 4096;
    *(u16 *)(full + OUT + 12) = 0xffff;
    *(u64 *)(full + OUT + 24) = 0x3000;
    memset(st, 0, sizeof st);
    st[1].off = 0xffffff00u;
    s = bad_snap(p);
    snap_put(s, "hda.regs", full, sizeof full);
    snap_put(s, "hda.stream", st, sizeof st);
    assert(!snap_close(s));
    load_bad(p);
    hda_render(sink);
    hda_poll();
    assert(rd(OUT + 3, 1) & 16);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    // hostile runtime counters: huge tick lag, absurd ring head/tail, huge WALCLK
    memset(full, 0, sizeof full);
    full[8] = 1, full[OUT] = 6;
    HdaSnapState v = {0};
    v.wal = ~0ull, v.ticks = 1ull << 40, v.done = 0, v.generation = 123, v.tail = 0xffffffffu, v.responses = ~0u;
    BlockSnap ring[16];
    memset(ring, 0, sizeof ring);
    s = bad_snap(p);
    snap_put(s, "hda.regs", full, sizeof full);
    snap_put(s, "hda.state", &v, sizeof v);
    snap_put(s, "hda.ring", ring, sizeof ring);
    assert(!snap_close(s));
    load_bad(p);
    assert(rd(0x30, 4) == 0);
    hda_render(sink);
    assert(rd(0x30, 4) == 0);
    rd(OUT + 4, 4);
    assert(rd(OUT + 3, 1) & 16);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
}
static void test_snap_regs(void) {
    enumerate();
    iverb(0x170501); // codec power 1
    iverb(0x370720); // pin 0x20
    iverb(0x23a030); // amp 0 = 0x30
    iverb(0x239020); // amp 1 = 0x20
    iverb(0x270620);                          // stream tag 0x20
    iverb(0x220000 | 0x4011);                 // codec format 44.1 kHz
    assert(iverb(0x1f0500) == 17 && iverb(0x3f0700) == 0x20);
    assert(iverb(0x2ba000) == 0x30 && iverb(0x2b0000) == 0x20);
    assert(iverb(0x2f0600) == 0x20 && iverb(0x2a0000) == 0x4011);
    wr(12, 1, 1);        // WAKE, a register the reset leaves at zero
    wr(0x70, 8, 0x4001); // position buffer at 0x4000, enabled
    wr(OUT + 8, 4, 0x2000);
    wr(OUT + 12, 2, 3);
    wr(OUT + 18, 2, 0x4011);
    wr(OUT + 24, 8, 0x3000);
    wr(OUT + 2, 1, 0x20);
    wr(IN + 8, 4, 0x3000);
    wr(IN + 18, 2, 0x11);
    wr(IN + 24, 8, 0x3100);
    { // leave a CORB response unread: RSTS set, the global interrupt asserted
        u8 wp = rd(0x48, 2) + 1;
        u32 cmd = 0x1f0005;
        memcpy(ram + 0x1000 + wp * 4, &cmd, 4);
        wr(0x48, 2, wp);
        u64 reply;
        memcpy(&reply, ram + 0x2000 + wp * 8, 8);
        assert(reply == 1 && line && rd(0x24, 4) == 0xc0000000 && rd(0x5d, 1) == 1);
    }
    u32 wal = rd(0x30, 4);
    assert(line);
    snap_capture();
    char p[] = "/tmp/check_hdaXXXXXX";
    write_snap(p);
    hda_reset(&c); // the fresh process's init, then time passes before the load
    assert(!rd(8, 4));
    wr(8, 4, 1);
    ns = 1000; // the Mac restarted: its clock is behind what WALCLK has counted, which must not jump
    read_snap(p);
    unlink(p);
    snap_check_regs();
    assert(line); // the pending global interrupt is raised again
    assert(rd(0x30, 4) == wal);
    ns += 1000000;
    assert(rd(0x30, 4) == wal + 24000); // and then runs on from there
    assert(iverb(0x1f0500) == 17 && iverb(0x3f0700) == 0x20);
    assert(iverb(0x2ba000) == 0x30 && iverb(0x2b0000) == 0x20);
    assert(iverb(0x2f0600) == 0x20 && iverb(0x2a0000) == 0x4011);
}
static void setup44(void) {
    enumerate();
    iverb(0x270610);
    iverb(0x220000 | 0x4011);
    iverb(0x23a030); // amps the reset does not leave: the samples carry them
    iverb(0x239020);
    wr(0x70, 8, 0x4001);
    run(OUT, 0x4011);
}
static s16 ref[40][2 * HDA_FRAMES];
static u32 refpos[40];
static void test_snap_stream(void) {
    setup44();
    for (int k = 0; k < 40; k++) {
        consume();
        memcpy(ref[k], sink, sizeof sink);
        refpos[k] = rd(OUT + 4, 4);
    }
    setup44();
    for (int k = 0; k < 20; k++) {
        consume();
        assert(!memcmp(sink, ref[k], sizeof sink) && rd(OUT + 4, 4) == refpos[k]);
    }
    u32 wal = rd(0x30, 4);
    snap_capture();
    char p[] = "/tmp/check_hdaXXXXXX";
    write_snap(p);
    enumerate(); // scribble over everything, as a fresh process's init and another stream would
    wr(0x70, 8, 0x4001);
    run(OUT, 0x11);
    memset(ram + 0x5000, 0, 1024);
    memset(ram + 0x5000 + 8192, 0, SIZE - 1024);
    for (int k = 0; k < 20; k++)
        consume();
    memcpy(ram + 0x5000, wave, 1024); // the guest's sample buffers come back with its RAM
    memcpy(ram + 0x5000 + 8192, wave + 512, SIZE - 1024);
    read_snap(p);
    unlink(p);
    snap_check_regs();
    assert(line); // the stream's buffer-complete interrupt is pending again
    assert(rd(0x30, 4) == wal && rd(OUT + 4, 4) == refpos[19]);
    for (int k = 20; k < 40; k++) { // the next samples and positions are the uninterrupted run's
        consume();
        assert(!memcmp(sink, ref[k], sizeof sink));
        check(OUT, refpos[k]);
    }
    wr(OUT, 1, 0);
}
static void setup_bdl(void) {
    enumerate();
    iverb(0x270610);
    iverb(0x220000 | 0x4011);
    iverb(0x23a030);
    iverb(0x239020);
    wr(0x70, 8, 0x4001);
    struct { u64 pa; u32 len, flags; } bd[4] = {
        {0x5000, 1024, 1}, {0x5400, 2048, 0}, {0x5c00, 1024, 0}, {0x6000, 4096, 0}};
    memcpy(ram + 0x3000, bd, sizeof bd);
    for (int k = 0; k < 4096; k++) {
        s16 v = (s16)((k * 37) % 20000 - 10000);
        memcpy(ram + 0x5000 + 2 * k, &v, 2);
    }
    wr(OUT, 1, 1);
    assert(rd(OUT, 1) == 1 && !rd(OUT + 4, 4));
    wr(OUT, 1, 0);
    wr(OUT + 24, 8, 0x3000);
    wr(OUT + 8, 4, 8192);
    wr(OUT + 12, 2, 3);
    wr(OUT + 18, 2, 0x4011);
    wr(OUT + 2, 1, 16);
    wr(OUT, 1, 6);
    assert(rd(OUT + 3, 1) == 32);
}
static void test_snap_resume(void) {
    setup_bdl();
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 1764 && rd(0x2004 + OUT, 4) == 1764);
    wr(OUT + 3, 1, 4); // entry 0 completed, entry 1 is in progress: clear the one interrupt
    assert(!line && !(rd(OUT + 3, 1) & 28));
    u32 pos = rd(OUT + 4, 4);
    char p[] = "/tmp/check_hdaXXXXXX";
    write_snap(p);
    static s16 ref2[8][2 * HDA_FRAMES];
    u32 refpos[8];
    for (int k = 0; k < 8; k++) {
        consume();
        assert(!line);
        memcpy(ref2[k], sink, sizeof sink);
        refpos[k] = rd(OUT + 4, 4);
    }
    enumerate(); // scribble over HDA state, as a fresh process would
    assert(!line && !rd(OUT, 4));
    read_snap(p);
    unlink(p);
    assert(!line); // no spurious interrupt on load
    assert(rd(OUT, 1) & 2); // RUN stays set
    assert(rd(OUT + 4, 4) == pos && rd(0x2004 + OUT, 4) == pos);
    u32 mem;
    memcpy(&mem, ram + 0x4008, 4);
    assert(mem == pos);
    for (int k = 0; k < 8; k++) { // same LPIB, same BDL entry, same samples and positions
        consume();
        assert(!line);
        assert(!memcmp(sink, ref2[k], sizeof sink));
        check(OUT, refpos[k]);
    }
    wr(OUT, 1, 0);
    wr(OUT + 3, 1, 4);
    assert(!line);
}
static void test_snap_stop(void) {
    setup44();
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 1764);
    wr(OUT, 1, 0);
    wr(OUT + 3, 1, 4);
    assert(!line && !(rd(OUT, 1) & 2));
    u32 pos = rd(OUT + 4, 4);
    char p[] = "/tmp/check_hdaXXXXXX";
    write_snap(p);
    enumerate();
    run(OUT, 0x11);
    read_snap(p);
    unlink(p);
    assert(!line);
    assert(!(rd(OUT, 1) & 2)); // still stopped
    assert(rd(OUT + 4, 4) == pos && rd(0x2004 + OUT, 4) == pos);
    u32 mem;
    memcpy(&mem, ram + 0x4008, 4);
    assert(mem == pos);
    for (int k = 0; k < 3; k++) {
        consume();
        assert(!line);
        check(OUT, pos);
        for (int j = 0; j < 2 * HDA_FRAMES; j++)
            assert(!sink[j]);
    }
}
static void test_corb_wrap(void) {
    enumerate();
    wr(0x5a, 2, 1);
    int start = rd(0x48, 2);
    for (int k = 0; k < 260; k++) assert(command(0xf0004) == 0x10001); // singles across the 255 -> 0 wrap
    int end = (start + 260) & 255;
    assert(rd(0x48, 2) == end && rd(0x4a, 2) == end && rd(0x58, 2) == end);
    // one batch (one CWP write) crossing the wrap: replies land in the wrapped slots, in order
    u32 cmds[10] = {0xf0004, 0x1f0005, 0x3f000c, 0x2f0009, 0xf0004, 0x1f0005, 0x3f000c, 0x2f0009, 0xf0004, 0x1f0005};
    u32 reps[10] = {0x10001, 1, 16, 0x1d, 0x10001, 1, 16, 0x1d, 0x10001, 1};
    for (int k = 0; k < 10; k++) memcpy(ram + 0x1000 + ((end + 1 + k) & 255) * 4, &cmds[k], 4);
    wr(0x48, 2, (end + 10) & 255);
    assert(rd(0x48, 2) == ((end + 10) & 255) && rd(0x4a, 2) == ((end + 10) & 255) && rd(0x58, 2) == ((end + 10) & 255));
    assert(line && rd(0x5d, 1) == 1);
    for (int k = 0; k < 10; k++) {
        u64 rep;
        memcpy(&rep, ram + 0x2000 + ((end + 1 + k) & 255) * 8, 8);
        assert(rep == reps[k]);
    }
    wr(0x5d, 1, 1);
    // CORBRPRST holds 1 until cleared (blocking CORB); RIRBWPRST is a self-clearing strobe
    wr(0x48, 2, 0); // CWP back at the reset value, as a driver leaves it for the resets
    wr(0x4a, 2, 0x8000);
    assert(rd(0x4a, 2) == 0x8000);
    {
        u32 c = 0xf0004;
        memcpy(ram + 0x1004, &c, 4);
        wr(0x48, 2, 1);
        assert(rd(0x4a, 2) == 0x8000); // blocked while CORBRPRST is held
        wr(0x4a, 2, 0);
        assert(rd(0x4a, 2) == 1); // runs as soon as CORBRPRST is cleared
        wr(0x4a, 2, 0x8000);
        assert(rd(0x4a, 2) == 0x8000);
        wr(0x48, 2, 0);
        wr(0x4a, 2, 0);
        assert(rd(0x4a, 2) == 0);
    }
    wr(0x58, 2, 0x8000);
    assert(rd(0x58, 2) == 0);
    assert(command(0xf0004) == 0x10001);
    // queued while RIRB DMA is off, processed when it is enabled (response interrupt still off)
    wr(0x5c, 1, 0);
    u8 wp = rd(0x48, 2) + 1;
    u32 cmd = 0xf0004;
    memcpy(ram + 0x1000 + wp * 4, &cmd, 4);
    wr(0x48, 2, wp);
    assert(rd(0x4a, 2) == wp - 1 && rd(0x58, 2) == wp - 1 && !line);
    wr(0x5c, 1, 2);
    assert(rd(0x4a, 2) == wp && rd(0x58, 2) == wp && rd(0x5d, 1) == 1 && !line);
    wr(0x5d, 1, 1);
    wr(0x5c, 1, 3);
    // RINT counts solicited responses: a batch of exactly the count interrupts
    wr(0x5a, 2, 2);
    u8 w0 = rd(0x48, 2);
    for (int k = 0; k < 2; k++) memcpy(ram + 0x1000 + ((w0 + 1 + k) & 255) * 4, &cmd, 4);
    wr(0x48, 2, (w0 + 2) & 255);
    assert(rd(0x5d, 1) == 1 && rd(0x58, 2) == ((w0 + 2) & 255));
    wr(0x5a, 2, 1);
}
static void test_unsol(void) {
    enumerate();
    assert(iverb(0x1f0800) == 0 && iverb(0x3f0800) == 0); // AFG and pin unsolicited responses off by default
    iverb(0x170885);                                     // AFG on, tag 5
    iverb(0x37089f);                                     // pin on, tag 0x1f
    assert(iverb(0x1f0800) == 0x85 && iverb(0x3f0800) == 0x9f);
    iverb(0x370805); // pin off again (enable bit clear), tag kept
    assert(iverb(0x3f0800) == 0x05);
    iverb(0x37089f);
    // this codec has no presence detect, so it never sends unsolicited responses: with the enable
    // on or off at the controller, RIRB gains exactly one entry per solicited command and the
    // unsolicited status bit (RSTS bit 2) never sets
    for (int uos = 0; uos <= 1; uos++) {
        wr(0x5c, 1, 3 | uos << 2); // RIRB DMA + response interrupt, unsolicited enable off/on
        wr(0x5d, 1, 1);
        u32 rwp0 = rd(0x58, 2);
        for (int k = 0; k < 3; k++) assert(command(0xf0004) == 0x10001);
        assert(rd(0x58, 2) == ((rwp0 + 3) & 255) && !rd(0x5d, 1));
        consume();
        assert(rd(0x58, 2) == ((rwp0 + 3) & 255) && !rd(0x5d, 1));
    }
    // unsolicited enable on but response interrupt off: the reply is recorded, the line stays down
    wr(0x5c, 1, 6);
    wr(0x5d, 1, 1);
    u8 wp = rd(0x48, 2) + 1;
    u32 cmd = 0xf0004;
    memcpy(ram + 0x1000 + wp * 4, &cmd, 4);
    wr(0x48, 2, wp);
    assert(rd(0x58, 2) == wp && rd(0x5d, 1) == 1 && !line && !(rd(0x24, 4) & 1u << 30));
    wr(0x5d, 1, 1);
    wr(0x5c, 1, 3);
    char p[] = "/tmp/check_hdaXXXXXX";
    write_snap(p);
    enumerate();
    read_snap(p);
    unlink(p);
    assert(iverb(0x1f0800) == 0x85 && iverb(0x3f0800) == 0x9f); // unsolicited control survives a round trip
}
static void test_stream_reset(void) {
    setup44();
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 1764);
    wr(OUT + 3, 1, 4);
    u32 savfmt = iverb(0x2a0000), savtag = iverb(0x2f0600);
    memset(ram + 0x4000, 0x5a, 16); // poison the position slots: the reset must zero OUT's
    wr(OUT, 1, 1);                  // SRST written straight over RUN
    assert(rd(OUT, 1) == 1 && rd(OUT + 3, 1) == 0 && rd(OUT + 4, 4) == 0 && rd(OUT + 8, 4) == 0 && rd(OUT + 12, 2) == 0 &&
           rd(OUT + 18, 2) == 0 && rd(OUT + 2, 1) == 0 && !rd(OUT + 24, 4) && !rd(OUT + 28, 4));
    assert(*(u32_ *)(ram + 0x4008) == 0);
    assert(rd(OUT + 14, 2) == 2 && rd(OUT + 16, 1) == 191); // fifo registers back to their reset values
    assert(iverb(0x2a0000) == savfmt && iverb(0x2f0600) == savtag); // the codec converter is not the stream's
    for (int k = 0; k < 3; k++) {
        consume();
        assert(rd(OUT + 4, 4) == 0 && *(u32_ *)(ram + 0x4008) == 0);
        for (int j = 0; j < 2 * HDA_FRAMES; j++) assert(!sink[j]);
    }
    wr(OUT, 1, 0);
    assert(rd(OUT, 1) == 0);
    wr(OUT, 1, 3); // SRST with RUN in the same write: stays reset, does not start
    assert(rd(OUT, 1) == 1 && rd(OUT + 3, 1) == 0);
    wr(OUT, 1, 7);
    assert(rd(OUT, 1) == 1);
    consume();
    assert(rd(OUT + 4, 4) == 0);
    wr(OUT, 1, 0);
    // a descriptor error from a bad format is cleared by the reset too
    wr(OUT + 24, 8, 0x3000);
    wr(OUT + 18, 2, 0x10); // mono: refused
    wr(OUT + 8, 4, 4096);
    wr(OUT + 12, 2, 1);
    wr(OUT + 2, 1, 16);
    wr(OUT, 1, 6);
    consume();
    assert(rd(OUT + 3, 1) & 16);
    wr(OUT, 1, 1);
    assert(rd(OUT + 3, 1) == 0);
    wr(OUT, 1, 0);
    // resetting OUT leaves IN running
    run(OUT, 0x11);
    run(IN, 0x11);
    consume();
    consume();
    assert(rd(IN + 4, 4) == 1920);
    wr(OUT, 1, 1);
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 0 && rd(IN + 4, 4) == (1920 + 1920) % SIZE);
    wr(IN, 1, 0);
    wr(OUT, 1, 0);
    // reprogrammed after the reset, the stream runs from the start of its buffer
    run(OUT, 0x11);
    assert(rd(OUT + 4, 4) == 0);
    consume();
    check(OUT, 960);
    wr(OUT, 1, 0);
}
static void test_posbuf(void) {
    enumerate();
    memset(ram + 0x4000, 0xaa, 0x200);
    run(OUT, 0x11);
    run(IN, 0x11);
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 1920 && rd(IN + 4, 4) == 1920);
    assert(*(u32_ *)(ram + 0x4000) == 0xaaaaaaaau && *(u32_ *)(ram + 0x4008) == 0xaaaaaaaau); // DP off: untouched
    wr(0x70, 8, 0x4001); // enabled mid-run: nothing is written until the next DMA tick
    assert(*(u32_ *)(ram + 0x4008) == 0xaaaaaaaau);
    consume();
    check(OUT, 2880);
    check(IN, 2880);
    wr(0x70, 8, 0x4101); // moved mid-run: the old slot keeps its last value
    assert(*(u32_ *)(ram + 0x4108) == 0xaaaaaaaau);
    consume();
    assert(rd(OUT + 4, 4) == 3840 && rd(IN + 4, 4) == 3840);
    assert(*(u32_ *)(ram + 0x4100) == 3840 && *(u32_ *)(ram + 0x4108) == 3840 && *(u32_ *)(ram + 0x4008) == 2880);
    wr(0x70, 8, 0x417f); // low address bits are ignored: still 0x4100
    consume();
    assert(rd(OUT + 4, 4) == 704 && *(u32_ *)(ram + 0x4108) == 704);
    wr(OUT, 1, 0);
    wr(IN, 1, 0);
    consume();
    consume();
    assert(rd(OUT + 4, 4) == 704 && *(u32_ *)(ram + 0x4108) == 704); // stopped: position and buffer frozen
    wr(IN, 1, 6);
    wr(OUT, 1, 6); // RUN again without a reset continues where it stopped
    consume();
    assert(rd(OUT + 4, 4) == 1664 && *(u32_ *)(ram + 0x4108) == 1664);
    wr(OUT, 1, 0);
    wr(IN + 3, 1, 4);
    wr(OUT + 3, 1, 4);
    wr(0x5d, 1, 1);
    run(OUT, 0x11);
    consume();
    consume();
    assert(*(u32_ *)(ram + 0x4108) == 1920);
    wr(0x70, 8, 0x4100); // DP off: a reset zeroes LPIB but leaves the buffer alone
    wr(OUT, 1, 1);
    assert(rd(OUT + 4, 4) == 0 && *(u32_ *)(ram + 0x4108) == 1920);
    wr(OUT, 1, 0);
    wr(IN, 1, 0);
}
static void fmt_stream(int fmt) {
    hda_reset(&c);
    wr(8, 1, 1);
    ns += 1000000;
    iverb(0x270610);
    iverb(0x220000 | fmt);
    struct { u64 pa; u32 len, flags; } bd = {0x5000, 40960, 0};
    memcpy(ram + 0x3000, &bd, sizeof bd);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    wr(0x70, 8, 0x4001);
    memset(ram + 0x4008, 0xaa, 4);
    wr(OUT + 24, 8, 0x3000);
    wr(OUT + 8, 4, 40960);
    wr(OUT + 12, 2, 0);
    wr(OUT + 18, 2, fmt);
    wr(OUT + 2, 1, 16);
    wr(OUT, 1, 6);
}
static void test_formats(void) {
    // every base/multiple/divisor combination: accepted up to 96 kHz, and the position then
    // advances by exactly that rate (5 ms per block, in 16-bit stereo frames)
    for (int base = 0; base < 2; base++) {
        int bhz = base ? 44100 : 48000, bnum = base ? 147 : 160;
        for (int mult = 0; mult < 8; mult++)
            for (int div = 0; div < 8; div++) {
                int fmt = (base ? 0x4000 : 0) | mult << 11 | div << 8 | 0x11;
                int accepted = bhz * (mult + 1) <= 96000 * (div + 1);
                fmt_stream(fmt);
                if (!accepted) {
                    consume();
                    consume();
                    assert(rd(OUT + 4, 4) == 0 && (rd(OUT + 3, 1) & 16) && *(u32_ *)(ram + 0x4008) == 0xaaaaaaaau);
                } else {
                    int rate = bnum * (mult + 1) * (840 / (div + 1));
                    for (int k = 1; k <= 12; k++) {
                        consume();
                        u32 pos = (u32)((u64)k * HDA_FRAMES * (u64)rate / (160 * 840) * 4 % 40960);
                        assert(rd(OUT + 4, 4) == pos && *(u32_ *)(ram + 0x4008) == pos && !(rd(OUT + 3, 1) & 16));
                    }
                }
                wr(OUT, 1, 0);
            }
    }
    // the input stream decodes the same format register
    fmt_stream(0x4011);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    wr(IN + 24, 8, 0x3000);
    wr(IN + 8, 4, 40960);
    wr(IN + 12, 2, 0);
    wr(IN + 18, 2, 0x4011);
    wr(IN + 2, 1, 16);
    wr(IN, 1, 6);
    consume();
    consume();
    assert(rd(IN + 4, 4) == 1764 && *(u32_ *)(ram + 0x4000) == 1764);
    wr(IN, 1, 0);
    // bits, channels and non-PCM that we do not accept: position stays at 0, descriptor error set
    int bad[] = {0x00, 0x01, 0x10, 0x12, 0x17, 0x21, 0x31, 0x41, 0x91, 0xff};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fmt_stream(bad[i]);
        consume();
        consume();
        assert(rd(OUT + 4, 4) == 0 && (rd(OUT + 3, 1) & 16));
        wr(OUT, 1, 0);
    }
}
// First in main: hda_render's ran/played0 are process-static, so no other stream here may have rendered yet.
static void test_gaps(void) {
    int k0 = kicks; // restored at the end: main counts kicks from 0
    enumerate();
    run(OUT, 0x11);
    u64 g = hda_gaps_total();
    for (int k = 0; k < 400; k++) { hda_render(sink); hda_poll(); } // (1) render, then poll: blocks made on time
    assert(hda_gaps_total() == g);
    for (int k = 0; k < 20; k++) hda_render(sink); // (2) no poll for 20 callbacks
    assert(hda_gaps_total() == g + 12); // the 8 lead blocks play, the next 12 are empty
    wr(OUT, 1, 0);
    wr(OUT, 1, 6); // (3) stop and restart the same stream, then repeat (1)
    g = hda_gaps_total();
    for (int k = 0; k < 400; k++) { hda_render(sink); hda_poll(); }
    assert(hda_gaps_total() == g); // a restart is a new generation: its lead is not counted (7d8f24c)
    wr(OUT, 1, 0);
    run(OUT, 0x11); // stop and restart by reset and reprogram, as a driver does: the same again
    g = hda_gaps_total();
    for (int k = 0; k < 400; k++) { hda_render(sink); hda_poll(); }
    assert(hda_gaps_total() == g);
    wr(OUT, 1, 0);
    run(IN, 0x11);
    hda_render(sink); // OUT stopped but IN active: this render does reach the branch that resets ran
    wr(IN, 1, 0);
    run(OUT, 0x11);
    g = hda_gaps_total();
    for (int k = 0; k < 400; k++) { hda_render(sink); hda_poll(); }
    assert(hda_gaps_total() == g);
    wr(OUT, 1, 0);
    kicks = k0;
}
static void test_xp(void) { // laid out as an AD1983, for XP's driver
    hda_xp = 1;
    enumerate_bus();
    assert(command(0xf0000) == 0x11d41983 && command(0xf0004) == 0x10001 && command(0x1f0004) == 0x30004);
    assert(command(0x3f0009) == 0x11 && command(0x4f0009) == 0xf00000);
    for (u32 pin = 5; pin <= 6; pin++) // the driver sets the volume of both
        assert(command(pin << 20 | 0xf0009) == 0x40010d && command(pin << 20 | 0xf0012) == 0x80051f1f
               && command(pin << 20 | 0xf000e) == 1 && command(pin << 20 | 0xf0200) == 3);
    assert(command(0x5f1c00) == 0x01014110 && command(0x6f1c00) == 0x411111f0);
    assert(command(0x5ba000) == 31 && command(0x5b8000) == 31); // full volume after a reset
    command(0x53a08b), command(0x539015);
    assert(command(0x5ba000) == 0x8b && command(0x5b8000) == 0x15);
    command(0x63b01f);
    assert(command(0x5ba000) == 0x8b); // the headphones' volume is not the line out's
    command(0x320011), command(0x370610);
    assert(command(0x3a0000) == 0x11 && command(0x3f0600) == 0x10);
    hda_xp = 0;
    hda_reset(&c);
}
static void start_in_buf(u32 buf_pa, u32 bytes, int fmt, u8 tag) {
    struct { u64 pa; u32 len, flags; } bd = {buf_pa, bytes, 0};
    memcpy(ram + 0x3100, &bd, sizeof bd);
    wr(IN, 1, 1);
    wr(IN, 1, 0);
    wr(IN + 24, 8, 0x3100);
    wr(IN + 8, 4, bytes);
    wr(IN + 12, 2, 0);
    wr(IN + 18, 2, fmt);
    wr(IN + 2, 1, tag);
    wr(IN, 1, 6);
}
static void check_stereo_eq(u32 pa, const s16 *mono, int frames) {
    const s16 *p = (const s16 *)(const void *)(ram + pa);
    for (int k = 0; k < frames; k++)
        assert(p[2 * k] == mono[k] && p[2 * k + 1] == mono[k]);
}
static void check_stereo_zero(u32 pa, int frames) {
    const s16 *p = (const s16 *)(const void *)(ram + pa);
    for (int k = 0; k < 2 * frames; k++)
        assert(p[k] == 0);
}
static void test_mic(void) {
    // Without hda_mic, every codec answer stays byte-for-byte as before (no nodes 4 or 5).
    hda_mic = 0;
    enumerate_bus();
    assert(command(0x1f0004) == 0x20002);
    assert(!command(0x4f0009) && !command(0x4f000a) && !command(0x4f000b) && !command(0x4f000d) && !command(0x4f000e));
    assert(!command(0x4f0200) && !command(0x4a0000) && !command(0x4f0600) && !command(0x4b2000) && !command(0x4b0000));
    assert(!command(0x5f0009) && !command(0x5f000c) && !command(0x5f1c00) && !command(0x5f0700) && !command(0x5f0800));
    command(0x424011), command(0x437030), command(0x470610), command(0x570720), command(0x570885);
    assert(!command(0x4a0000) && !command(0x4b2000) && !command(0x4b0000) && !command(0x4f0600) && !command(0x5f0700) && !command(0x5f0800));

    // With MIC_FILE="" and hda_mic = 1: never opens the Mac's microphone.
    setenv("MIC_FILE", "", 1);
    hda_mic = 1;
    enumerate_bus();
    assert(command(0x1f0004) == 0x20004);
    assert(command(0x4f0009) == 0x10011b && command(0x4f000a) == 0x20040 && command(0x4f000b) == 1 &&
           command(0x4f000d) == 0x80034640 && command(0x4f000e) == 1);
    assert(command(0x4f0200) == 5 && command(0x4f0201) == 0);
    assert(command(0x4a0000) == 0x11 && command(0x4f0600) == 0);
    assert(command(0x4b2000) == 64 && command(0x4b0000) == 64); // 0 dB default on both channels
    assert(!command(0x4ba000) && !command(0x4b2001)); // output query or nonzero index returns 0
    assert(command(0x5f0009) == 0x400001 && command(0x5f000c) == 0x20 && command(0x5f1c00) == 0x01a19120);
    assert(command(0x5f0700) == 0x20 && command(0x5f0800) == 0);
    command(0x424011), command(0x470630), command(0x570700), command(0x570885);
    command(0x43603a), command(0x435020); // left and right apart
    assert(command(0x4b2000) == 0x3a && command(0x4b0000) == 0x20);
    command(0x43b010), command(0x437110); // output-only and nonzero index ignored
    assert(command(0x4b2000) == 0x3a && command(0x4b0000) == 0x20);
    command(0x437080); // both muted
    assert(command(0x4b2000) == 0x80 && command(0x4b0000) == 0x80);
    assert(command(0x4a0000) == 0x4011 && command(0x4f0600) == 0x30 && command(0x5f0700) == 0 && command(0x5f0800) == 0x85);
    command(0x17ff00); // AFG reset resets ADC state and amp too
    assert(command(0x4a0000) == 0x11 && command(0x4f0600) == 0 && command(0x5f0700) == 0x20 && command(0x5f0800) == 0);
    assert(command(0x4b2000) == 64 && command(0x4b0000) == 64);

    // Known signal through mic_put: waits for 20 ms (960 frames), then arrives bit-exact in both channels.
    static s16 sig[6000];
    for (int k = 0; k < 6000; k++) {
        s16 v = (s16)((k * 131 + 17) ^ 0x1234);
        sig[k] = v ? v : 1;
    }
    iverb(0x420011), iverb(0x470610), iverb(0x570720), iverb(0x170500);
    memset(ram + 0x9000, 0x5a, 4800);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 720); // 15 ms < 20 ms: still priming
    consume();
    check_stereo_zero(0x9000, HDA_FRAMES);
    mic_put(sig + 720, 240); // now 960 = 20 ms: primed
    for (int b = 0; b < 4; b++) {
        consume();
        check_stereo_eq(0x9000 + (u32)(b + 1) * HDA_FRAMES * 4, sig + b * HDA_FRAMES, HDA_FRAMES);
    }

    // Underrun: gives silence and waits for 20 ms again.
    memset(ram + 0x9000, 0x5a, 4800);
    consume();
    check_stereo_zero(0x9000, HDA_FRAMES);
    mic_put(sig + 1000, 480); // 10 ms < 20 ms: still waiting
    consume();
    check_stereo_zero(0x9000 + HDA_FRAMES * 4, HDA_FRAMES);
    mic_put(sig + 1480, 480); // now 20 ms: resumes bit-exact
    consume();
    check_stereo_eq(0x9000 + 2 * HDA_FRAMES * 4, sig + 1000, HDA_FRAMES);

    // Overflow: > 80 ms (3840 frames) skips down to 20 ms (960 frames); full ring drops excess.
    wr(IN, 1, 0);
    memset(ram + 0x9000, 0x5a, 4800);
    start_in_buf(0x9000, 4800, 0x11, 0x10); // mic_run(1) empties the ring
    mic_put(sig, 4800); // 100 ms > 80 ms
    consume();
    check_stereo_eq(0x9000, sig + 4800 - 960, HDA_FRAMES);
    wr(IN, 1, 0);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 5000);
    mic_put(sig, 5000); // exceeds 8192 ring capacity: excess dropped without corruption
    consume();
    check_stereo_eq(0x9000, sig + (8192 - 5000) - 960, HDA_FRAMES);

    // Wrong tag, pin off, codec powered down, and other formats all record zeros.
    wr(IN, 1, 0);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 2400);
    iverb(0x470620); // wrong tag
    memset(ram + 0x9000, 0x5a, 4800);
    consume();
    check_stereo_zero(0x9000, HDA_FRAMES);
    iverb(0x470610);
    iverb(0x570700); // pin input off
    consume();
    check_stereo_zero(0x9000 + HDA_FRAMES * 4, HDA_FRAMES);
    iverb(0x570720);
    iverb(0x170503); // codec powered down
    consume();
    check_stereo_zero(0x9000 + 2 * HDA_FRAMES * 4, HDA_FRAMES);
    iverb(0x170500);
    iverb(0x424011); // ADC format mismatch
    consume();
    check_stereo_zero(0x9000 + 3 * HDA_FRAMES * 4, HDA_FRAMES);
    wr(IN, 1, 0);
    memset(ram + 0x9000, 0x5a, 4800);
    start_in_buf(0x9000, 4800, 0x4011, 0x10); // 44.1 kHz (both stream and ADC): zeros
    mic_put(sig, 2400);
    consume();
    check_stereo_zero(0x9000, 220);
    wr(IN, 1, 0);
    iverb(0x420011);

    // Short tick (< HDA_FRAMES): paced mode with two 128-frame (512-byte) BDL entries.
    hda_pace_enable(1);
    struct { u64 pa; u32 len, flags; } sbd[2] = {{0x9000, 512, 1}, {0x9200, 512, 1}};
    memcpy(ram + 0x3100, sbd, sizeof sbd);
    memset(ram + 0x9000, 0x5a, 1024);
    wr(IN, 1, 1);
    wr(IN, 1, 0);
    wr(IN + 24, 8, 0x3100);
    wr(IN + 8, 4, 1024);
    wr(IN + 12, 2, 1);
    wr(IN + 18, 2, 0x11);
    wr(IN + 2, 1, 0x10);
    wr(IN, 1, 6);
    mic_put(sig, 1200);
    ns += 2700000; // ~2.7 ms: advances 128 frames (< 240)
    hda_poll();
    assert(rd(IN + 4, 4) == 512);
    check_stereo_eq(0x9000, sig, 128);
    wr(IN + 3, 1, 4);
    ns += 2700000;
    hda_poll();
    assert(rd(IN + 4, 4) == 0);
    check_stereo_eq(0x9200, sig + 128, 128);
    wr(IN, 1, 0);
    wr(IN + 3, 1, 4);
    hda_pace_enable(0);
    enumerate_bus(); // resync done == ticks after paced mode

    // ADC input amplifier: half gain (-6 dB = step 58 = 0x3a), mute per channel, bit-exact at 0 dB.
    iverb(0x420011), iverb(0x470610), iverb(0x570720), iverb(0x170500);
    memset(ram + 0x9000, 0x5a, 4800);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 2400);
    int g58 = (int)(32768 * pow(10, -6. / 20.));
    iverb(0x43603a), iverb(0x435080); // left -6 dB (~half), right muted
    consume();
    {
        const s16 *p = (const s16 *)(const void *)(ram + 0x9000);
        for (int k = 0; k < HDA_FRAMES; k++)
            assert(p[2 * k] == (s16)(sig[k] * g58 / 32768) && p[2 * k + 1] == 0);
    }
    iverb(0x4360c0), iverb(0x435040); // left muted (with gain bits set), right 0 dB (bit-exact)
    consume();
    {
        const s16 *p = (const s16 *)(const void *)(ram + 0x9000 + HDA_FRAMES * 4);
        for (int k = 0; k < HDA_FRAMES; k++)
            assert(p[2 * k] == 0 && p[2 * k + 1] == sig[HDA_FRAMES + k]);
    }
    iverb(0x437040); // both back to 0 dB: bit-exact on both channels
    consume();
    check_stereo_eq(0x9000 + 2 * HDA_FRAMES * 4, sig + 2 * HDA_FRAMES, HDA_FRAMES);
    iverb(0x437046); // both +6 dB, the top: too loud is cut off, not wrapped
    consume();
    {
        const s16 *p = (const s16 *)(const void *)(ram + 0x9000 + 3 * HDA_FRAMES * 4);
        int top = 32768 * pow(10, 6 / 20.);
        for (int k = 0; k < HDA_FRAMES; k++) {
            int x = sig[3 * HDA_FRAMES + k] * top / 32768;
            x = x > 32767 ? 32767 : x < -32768 ? -32768 : x;
            assert(p[2 * k] == x && p[2 * k + 1] == x);
        }
    }
    iverb(0x437040);
    wr(IN, 1, 0);

    // For Vista the level has a range of 0..12 with 0 dB in the middle, where Vista starts: bit-exact there.
    hda_vista = 1;
    iverb(0x17ff00);
    assert(iverb(0x4f000d) == 0x80030c06 && iverb(0x4b2000) == 6 && iverb(0x4b0000) == 6);
    iverb(0x420011), iverb(0x470610), iverb(0x570720), iverb(0x170500);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 2400);
    iverb(0x436000); // left -6 dB, right 0 dB
    consume();
    for (int k = 0; k < HDA_FRAMES; k++) {
        const s16 *p = (const s16 *)(const void *)(ram + 0x9000);
        assert(p[2 * k] == (s16)(sig[k] * g58 / 32768) && p[2 * k + 1] == sig[k]);
    }
    wr(IN, 1, 0);
    // A saved machine keeps the range its guest knows; a file without the record has the long one.
    char pv[] = "/tmp/check_hdaXXXXXX";
    write_snap(pv);
    hda_vista = 0;
    read_snap(pv);
    unlink(pv);
    assert(hda_vista == 1 && iverb(0x4b2000) == 0 && iverb(0x4b0000) == 6);
    hda_vista = 0;
    iverb(0x17ff00);

    // Save and load with "hda.adc" record (including amp), an older 6-byte record (loads as 0 dB), and without it.
    iverb(0x420011), iverb(0x470610), iverb(0x570720), iverb(0x570887);
    iverb(0x43603a), iverb(0x435080);
    char p1[] = "/tmp/check_hdaXXXXXX";
    write_snap(p1);
    iverb(0x17ff00);
    assert(iverb(0x4a0000) == 0x11 && iverb(0x4f0600) == 0 && iverb(0x5f0700) == 0x20 && iverb(0x5f0800) == 0);
    assert(iverb(0x4b2000) == 64 && iverb(0x4b0000) == 64);
    read_snap(p1);
    unlink(p1);
    assert(iverb(0x4a0000) == 0x11 && iverb(0x4f0600) == 0x10 && iverb(0x5f0700) == 0x20 && iverb(0x5f0800) == 0x87);
    assert(iverb(0x4b2000) == 0x3a && iverb(0x4b0000) == 0x80);
    // Restored gain/mute is active when recording after resume.
    memset(ram + 0x9000, 0x5a, 4800);
    start_in_buf(0x9000, 4800, 0x11, 0x10);
    mic_put(sig, 1200);
    consume();
    {
        const s16 *p = (const s16 *)(const void *)(ram + 0x9000);
        for (int k = 0; k < HDA_FRAMES; k++)
            assert(p[2 * k] == (s16)(sig[k] * g58 / 32768) && p[2 * k + 1] == 0);
    }
    wr(IN, 1, 0);

    // Older 6-byte "hda.adc" record (before input amp): loads fmt/pin/tag/unsol and 0 dB gain.
    {
        struct { u16 fmt; u8 pin, tag, unsol, pad; } old = {0x11, 0x20, 0x10, 0x85, 0};
        char pold[] = "/tmp/check_hdaXXXXXX";
        Snap *so = bad_snap(pold);
        snap_put(so, "hda.adc", &old, sizeof old);
        assert(!snap_close(so));
        iverb(0x424011), iverb(0x470630), iverb(0x570700), iverb(0x570800), iverb(0x437080);
        read_snap(pold);
        unlink(pold);
        assert(iverb(0x4a0000) == 0x11 && iverb(0x4f0600) == 0x10 && iverb(0x5f0700) == 0x20 && iverb(0x5f0800) == 0x85);
        assert(iverb(0x4b2000) == 64 && iverb(0x4b0000) == 64);
        memset(ram + 0x9000, 0x5a, 4800);
        start_in_buf(0x9000, 4800, 0x11, 0x10);
        mic_put(sig, 1200);
        consume();
        check_stereo_eq(0x9000, sig, HDA_FRAMES);
        wr(IN, 1, 0);
    }

    hda_mic = 0; // saved without "hda.adc"
    char p2[] = "/tmp/check_hdaXXXXXX";
    write_snap(p2);
    hda_mic = 1;
    iverb(0x424011), iverb(0x470630), iverb(0x570700), iverb(0x570887), iverb(0x437080);
    read_snap(p2);
    unlink(p2);
    assert(iverb(0x4a0000) == 0x11 && iverb(0x4f0600) == 0 && iverb(0x5f0700) == 0x20 && iverb(0x5f0800) == 0);
    assert(iverb(0x4b2000) == 64 && iverb(0x4b0000) == 64);

    hda_mic = 0;
    hda_reset(&c);
}
int main(void) {
    test_xp();
    enumerate();
    for (int k = 0; k < SIZE / 4; k++)
        wave[2*k] = 16000 * sin(k * 2 * M_PI / 32), wave[2*k+1] = -wave[2*k];
    test_gaps();
    wr(0x70, 8, 0x4001);
    run(OUT, 0x11);
    ns += 1000000000;
    check(OUT, 0);
    for (int k = 0; k < 64; k++) {
        consume();
        check(OUT, (k + 1) * 960 % SIZE);
        if (k >= 8) // the device makes blocks eight ahead of the speakers
            for (int j = 0; j < 480; j++)
                assert(sink[j] == wave[((k - 8) * 480 + j) % (SIZE / 2)]);
        int pos = k * 960 % SIZE;
        assert(line == (pos < 1024 && pos + 960 >= 1024));
        if (line) {
            assert(rd(0x24, 4) == 0x80000002);
            wr(OUT + 3, 1, 4);
            assert(!line);
        }
    }
    command(0x23a080);
    command(0x23903a);
    for (int k = 0; k < 9; k++) consume(); // eight blocks ahead
    assert(!sink[16] && sink[17] < -8000 && sink[17] > -8030);
    wr(OUT, 1, 0);
    consume();
    assert(kicks == 73 && !sink[17]);
    check(OUT, 73 * 960 % SIZE);
    wr(OUT, 1, 1);
    command(0x23b040);
    run(OUT, 0x4011);
    memset(ram + 0x9000, 0xff, 1024);
    run(IN, 0x11);
    for (int k = 1; k <= 200; k++) {
        consume();
        check(OUT, (k * 441 / 2 * 4) % SIZE);
        check(IN, k * 960 % SIZE);
        if (k == 9) assert(sink[20] > 15000 && sink[21] == -sink[20]);
        wr(IN + 3, 1, 4);
        wr(OUT + 3, 1, 4);
    }
    for (int k = 0; k < 1024; k++) assert(!ram[0x9000 + k]);
    for (int k = 0; k < 12; k++) hda_render(sink); // what was made ahead drains
    assert(!sink[20]);
    hda_poll();
    check(OUT, (212 * 441 / 2 * 4) % SIZE);
    check(IN, 212 * 960 % SIZE);
    wr(IN, 1, 1);
    wr(OUT, 1, 1);
    wr(OUT, 1, 0);
    wr(OUT + 24, 8, sizeof ram);
    wr(OUT + 18, 2, 0x11);
    wr(OUT + 8, 4, SIZE);
    wr(OUT, 1, 18);
    consume();
    assert(line && (rd(OUT + 3, 1) & 16));
    check(OUT, 0);
    wr(0x20, 4, 0);
    assert(!line && rd(0x24, 4) == 0x80000002);
    wr(8, 4, 0);
    assert(!line && !rd(OUT, 4) && !rd(IN, 4) && !rd(0x58, 2));
    test_snap_regs();
    test_snap_stream();
    test_hostile();
    test_snap_resume();
    test_snap_stop();
    test_corb_wrap();
    test_unsol();
    test_stream_reset();
    test_posbuf();
    test_formats();
    test_mic();
    puts("HDA OK");
}
