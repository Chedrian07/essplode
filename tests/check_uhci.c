// SPDX-License-Identifier: GPL-3.0-only
// make build/check_uhci && build/check_uhci: the UHCI controllers driven as a guest's driver would, with a game controller on them
#include "../src/uhci.h"
#include "../src/pc.h"
#include "../src/xhci.h"
#include "../src/usb.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static u8 ram[1 << 20];
static u64 clock_ns = 1000000000;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
static int line[UHCI_N], kicks, raised;
u64 host_ns(void) { return clock_ns; }
void pc_kick(void) { kicks++; }
void xhci_irq(int on) { (void)on; }
void uhci_irq(int k, int on) { line[k] = on, raised++; }
uint64_t usb_connection(void) { return 0; }
UsbRequest *usb_take(void) { return NULL; }
void usb_submit(UsbRequest *r) { (void)r; assert(0); }
void usb_cancel(UsbRequest *r) { (void)r; assert(0); }

enum { FRAMES = 0x1000, QH = 0x2000, QH2 = 0x2010, TDS = 0x3000, BUF = 0x4000, ACTIVE = 1 << 23, IOC = 1 << 24, SPD = 1 << 29 };
enum { IN = 0x69, OUT = 0xe1, SETUP = 0x2d };
static u32 g32(u32 a) { u32 v; memcpy(&v, ram + a, 4); return v; }
static void p32(u32 a, u32 v) { memcpy(ram + a, &v, 4); }
static u32 in(int k, u32 r) { return uhci_io(k, r, 2, 0, 0); }
static void out(int k, u32 r, u32 v) { uhci_io(k, r, 2, 1, v); }
static u64 step(int k, int ms) { u64 t = 0; while (ms--) clock_ns += 1000000, t = uhci_poll(k, 1); return t; }
static void td(int i, int last, int pid, int addr, int ep, u32 len, u32 buf, u32 flags) {
    u32 a = TDS + i * 16;
    p32(a, last ? 1 : (a + 16) | 4), p32(a + 4, ACTIVE | flags), p32(a + 8, (len - 1 & 0x7ff) << 21 | (u32)ep << 15 | (u32)addr << 8 | pid), p32(a + 12, buf);
}
static u32 st(int i) { return g32(TDS + i * 16 + 4); }
static int len(int i) { return st(i) + 1 & 0x7ff; }
static void go(int k, int ms) { p32(QH + 4, TDS), step(k, ms); }
static int control(int k, int addr, const u8 *s, u32 n) { // returns the bytes that came or went
    int i = 0, isin = s[0] >> 7;
    memcpy(ram + BUF, s, 8);
    td(i++, 0, SETUP, addr, 0, 8, BUF, 0);
    for (u32 at = 0; at < n; at += 8) td(i++, 0, isin ? IN : OUT, addr, 0, n - at < 8 ? n - at : 8, BUF + 0x100 + at, isin ? SPD : 0);
    td(i, 1, n && isin ? OUT : IN, addr, 0, 0, 0, IOC);
    go(k, 1);
    for (int j = 0; j <= i; j++)
        if (st(j) & 1 << 22) return -1;
    if (g32(QH + 4) != 1) { // a short packet stopped the queue: the driver moves on to the last stage
        assert(in(k, 2) & 1);
        go(k, 0), p32(QH + 4, TDS + i * 16), step(k, 1);
    }
    int got = 0;
    for (int j = 0; j <= i; j++) {
        if (st(j) & 1 << 22) return -1;
        if (j && j < i && !(st(j) & ACTIVE)) got += len(j);
    }
    assert(!(st(i) & ACTIVE) && in(k, 2) & 1 && line[k]);
    out(k, 2, 0x3f);
    assert(!line[k]);
    return got;
}
static void start(int k) {
    out(k, 0, 2); // reset
    assert(in(k, 0) == 0 && in(k, 2) == 0x20 && uhci_io(k, 12, 1, 0, 0) == 0x40);
    for (int i = 0; i < 1024; i++) p32(FRAMES + i * 4, QH | 2);
    p32(QH, 1), p32(QH + 4, 1);
    uhci_io(k, 8, 4, 1, FRAMES), out(k, 6, 0), out(k, 4, 15), out(k, 0, 0xc1);
    assert(uhci_io(k, 8, 4, 0, 0) == FRAMES && !(in(k, 2) & 0x20) && kicks);
}
static void enable(int k, int p) {
    out(k, 16 + p * 2, 0x200), out(k, 16 + p * 2, 0), out(k, 16 + p * 2, 14);
    assert((in(k, 16 + p * 2) & 0x7f) == 0x15); // connected, enabled, full speed, change cleared
}
static u32 rnd(void) { static u32 r = 12345; return r = r * 1664525 + 1013904223, r >> 8; }
int main(void) {
    static CPU c;
    c.ram = ram, c.ramsize = sizeof ram;
    setenv("UHCI", "1", 1), unsetenv("XHCI"), unsetenv("SF_TABLET"), unsetenv("SF_PADS");
    assert(usb_uhci_enabled() && usb_pads_enabled() && !usb_xhci_enabled());
    uhci_reset(&c);
    for (int k = 0; k < UHCI_N; k++) {
        start(k);
        assert(in(k, 16) == 0x80 && in(k, 18) == 0x80 && !(in(k, 20) & 0x80)); // two ports, empty
        step(k, 5);
        assert(in(k, 6) == 5);
        clock_ns += 3000000; // the frame number moves between polls too
        assert(in(k, 6) == 8);
        clock_ns += 5000000000; // held up for a long time
        assert(uhci_poll(k, 1) > clock_ns && in(k, 6) == (8 + 5000) % 2048);
    }
    // Plugged in: controller 2 is on the first port of the second controller
    XhciPad s = {.buttons = PAD_A, .lt = 9, .lx = -2};
    xhci_pad(2, 1, &s);
    step(0, 1), step(1, 1);
    assert(!(in(0, 16) & 1) && (in(1, 16) & 0x17) == 0x13 && !(in(1, 18) & 1));
    static const u8 dev[] = {0x80, 6, 0, 1, 0, 0, 64, 0}, conf[] = {0x80, 6, 0, 2, 0, 0, 255, 0}, addr[] = {0, 5, 7, 0, 0, 0, 0, 0},
                    set[] = {0, 9, 1, 0, 0, 0, 0, 0}, bad[] = {0x80, 6, 0, 9, 0, 0, 8, 0}, name[] = {0x80, 6, 2, 3, 9, 4, 255, 0};
    assert(control(1, 0, dev, 64) == -1); // not enabled: nothing answers
    out(1, 2, 0x3f);
    enable(1, 0);
    assert(control(1, 0, dev, 64) == 18 && ram[BUF + 0x108] == 0x5e && ram[BUF + 0x10a] == 0x8e);
    assert(control(1, 0, addr, 0) == 0);
    assert(control(1, 0, dev, 64) == -1), out(1, 2, 0x3f); // it moved
    assert(control(1, 7, conf, 255) == 49 && ram[BUF + 0x102] == 49);
    assert(control(1, 7, name, 255) == 22);
    assert(control(1, 7, bad, 8) == -1), out(1, 2, 0x3f); // stalled, and the next one works
    assert(!xhci_pad_ready(2));
    assert(control(1, 7, set, 0) == 0 && xhci_pad_ready(2));
    // Reports: one waits already, then none until something changes
    td(0, 1, IN, 7, 1, 32, BUF, IOC | SPD);
    go(1, 1);
    assert(!(st(0) & ACTIVE) && len(0) == 20 && ram[BUF + 1] == 20 && ram[BUF + 3] == 0x10 && ram[BUF + 4] == 9 && ram[BUF + 6] == 0xfe);
    assert(line[1]);
    int r0 = raised;
    step(1, 5);
    assert(line[1] && raised == r0); // each call kicks the core that polls
    out(1, 2, 0x3f);
    td(0, 1, IN, 7, 1, 32, BUF, IOC);
    go(1, 5);
    assert(st(0) & ACTIVE && st(0) & 1 << 19 && !line[1]); // NAK
    s.buttons = PAD_B, xhci_pad(2, 1, &s);
    step(1, 1);
    assert(!(st(0) & ACTIVE) && ram[BUF + 3] == 0x20 && line[1] && g32(QH + 4) == 1);
    out(1, 2, 0x3f);
    // A report between the packets of a control transfer
    memcpy(ram + BUF, conf, 8);
    td(0, 0, SETUP, 7, 0, 8, BUF, 0), td(1, 0, IN, 7, 0, 8, BUF + 0x100, 0), td(2, 0, IN, 7, 0, 8, BUF + 0x108, 0), td(3, 0, IN, 7, 0, 8, BUF + 0x110, 0);
    td(4, 0, IN, 7, 1, 32, BUF + 0x200, 0), td(5, 1, IN, 7, 0, 8, BUF + 0x118, IOC);
    s.buttons = PAD_A, xhci_pad(2, 1, &s);
    go(1, 1);
    assert(len(4) == 20 && len(5) == 8 && !memcmp(ram + BUF + 0x118, (u8[]){0x81, 20, 0, 0, 0, 0, 0x13, 1}, 8));
    for (int j = 0; j < 40; j++) td(j, j == 39, IN, 7, 0, 8, BUF + 0x300, 0); // more than there is
    go(1, 1);
    assert(len(2) == 1 && !len(3) && !len(39));
    out(1, 2, 0x3f);
    out(1, 4, 0x0a05), out(1, 4, 15); // registers an odd way
    assert(uhci_io(1, 7, 2, 0, 0) == (in(1, 6) >> 8 | uhci_io(1, 8, 1, 0, 0) << 8));
    td(0, 1, OUT, 7, 1, 8, BUF, IOC); // vibration is accepted
    go(1, 1);
    assert(!(st(0) & (ACTIVE | 1 << 22)) && len(0) == 8);
    out(1, 2, 0x3f);
    // A ring of queues, broken links and lengths, and no bus mastering: none may hang or write
    td(0, 1, IN, 7, 1, 32, BUF, IOC);
    p32(QH, QH2 | 2), p32(QH + 4, TDS), p32(QH2, QH | 2), p32(QH2 + 4, 1);
    step(1, 3);
    p32(QH, 0xfffffff0 | 2);
    step(1, 3);
    p32(QH, 1), p32(TDS, TDS), p32(QH + 4, TDS), p32(TDS + 8, 0x7feu << 21 | 1 << 15 | 7 << 8 | IN);
    step(1, 3);
    p32(FRAMES, TDS);
    for (int i = 0; i < 1024; i++) p32(FRAMES + i * 4, TDS); // a TD that points at itself
    step(1, 3);
    for (int i = 0; i < 1024; i++) p32(FRAMES + i * 4, QH | 2);
    td(0, 1, IN, 7, 1, 32, BUF, IOC);
    p32(QH + 4, TDS), out(1, 2, 0x3f);
    s.buttons = 0, xhci_pad(2, 1, &s);
    clock_ns += 1000000, uhci_poll(1, 0);
    assert(st(0) & ACTIVE);
    // Suspend and resume: unplugged, then back
    char path[] = "/tmp/check_uhci.XXXXXX";
    assert(mkstemp(path) >= 0);
    snap_clock = clock_ns;
    u32 was = in(1, 6);
    Snap *sn = snap_create(path);
    uhci_save(sn);
    assert(!snap_close(sn) && (sn = snap_open(path)));
    uhci_reset(&c);
    snap_clock = clock_ns += 7000000000;
    assert(uhci_load(sn) && in(1, 6) == was && in(1, 0) == 0xc1 && (in(1, 16) & 0xf) == 0xa && !xhci_pad_ready(2));
    snap_close(sn), unlink(path);
    step(1, 1);
    assert((in(1, 16) & 7) == 3); // connected, and still to be enabled
    // Unplugged for good
    enable(1, 0);
    xhci_pad(2, 0, NULL);
    step(1, 1);
    assert((in(1, 16) & 0xf) == 0xa);
    // A suspended bus wakes when one is plugged in
    out(1, 0, 8);
    out(1, 2, 0x3f);
    xhci_pad(2, 1, NULL);
    assert(!uhci_poll(1, 1) && in(1, 2) & 4 && line[1]);
    // Random writes and random memory
    for (int i = 0; i < 200000; i++) {
        if (i % 1000 == 0) for (u32 a = 0; a < 0x8000; a += 4) p32(a, rnd() & 3 ? rnd() & 0x7fff : rnd() << 8 ^ rnd());
        if (i % 50 == 0) uhci_io(1, 8, 4, 1, 0x1000), out(1, 0, 1);
        int n = 1 << rnd() % 3;
        uhci_io(rnd() & 1, rnd() % 32 & -n, n, rnd() & 1, rnd());
        clock_ns += rnd() % 3000000;
        uhci_poll(rnd() & 1, 1);
    }
    puts("UHCI OK");
}
