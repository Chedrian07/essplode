// SPDX-License-Identifier: GPL-3.0-only
// UHCI host controllers (Universal Host Controller Interface 1.1) that have game controllers on their ports. The guest
// describes transfers in memory: 1024 frame pointers, one per millisecond, each to a chain of queue heads (QH) and transfer
// descriptors (TD), one TD for each packet. The frames run from uhci_poll, under pc_lock.
#include "uhci.h"
#include "pc.h"
#include "usb.h"
#include "xhci.h"
#include <stdlib.h>
#include <string.h>

enum { RS = 1, HCRESET = 2, GRESET = 4, EGSM = 8, FGR = 16 };                      // USBCMD
enum { S_INT = 1, S_ERR = 2, S_RESUME = 4, S_HALTED = 0x20 };                      // USBSTS
enum { I_ERR = 1, I_RESUME = 2, I_IOC = 4, I_SHORT = 8 };                          // USBINTR
enum { P_CCS = 1, P_CSC = 2, P_PE = 4, P_PEC = 8, P_J = 0x10, P_RD = 0x40, P_ONE = 0x80, P_PR = 0x200, P_SUSP = 0x1000 };
enum { T_TIMEOUT = 1 << 18, T_NAK = 1 << 19, T_STALLED = 1 << 22, T_ACTIVE = 1 << 23, T_IOC = 1 << 24, T_SPD = 1 << 29 };
enum { NAK = -1, STALL = -2, GONE = -3, CONTROL_MAX = 1024, MS = 1000000, CATCH_UP = 64 };

typedef struct { // the device on a port: game controller 2 * k + port
    u8 addr, setup[8], stalled;
    u32 off;       // of the control transfer's data
    UsbRequest *r, *r1; // with CONTROL_MAX bytes; r1 for the other endpoints, whose packets come between those of a control transfer
} Dev;
static struct {
    u32 cmd, sts, intr, frnum, base, sof, port[UHCI_PORTS];
    int line; // the interrupt line; -1: not known
    int why; // which of I_IOC and I_SHORT set S_INT
    u64 at;  // when frame frnum starts
    u64 busy; // when a transfer last got on
    Dev dev[UHCI_PORTS];
} hc[UHCI_N];
static CPU *cpu;

static int rd(u32 a, void *p, u32 n) {
    if ((u64)a + n > cpu->ramsize) return 0;
    memcpy(p, cpu->ram + a, n);
    return 1;
}
static void wr(u32 a, const void *p, u32 n) {
    while (n && (u64)a + n <= cpu->ramsize) { // the JIT's invalidation takes a page at a time
        u32 k = 4096 - (a & 4095);
        if (k > n) k = n;
        ram_write(cpu, a, p, k);
        a += k, p = (const u8 *)p + k, n -= k;
    }
}
static void irq(int k) {
    int on = (hc[k].sts & S_INT && hc[k].why & hc[k].intr) || (hc[k].sts & S_ERR && hc[k].intr & I_ERR) ||
             (hc[k].sts & S_RESUME && hc[k].intr & I_RESUME);
    if (on != hc[k].line) uhci_irq(k, hc[k].line = on); // only a change: it kicks the core that calls uhci_poll, which comes here again
}
static int running(int k) { return (hc[k].cmd & (RS | EGSM | GRESET)) == RS; }
static u64 passed(int k, u64 now) { return running(k) && now > hc[k].at ? (now - hc[k].at) / MS : 0; } // frames not run yet

static void dev_reset(int k, int p) {
    Dev *d = &hc[k].dev[p];
    d->addr = d->stalled = 0, d->off = 0;
    memset(d->setup, 0, 8);
    d->r->actual = 0;
    xhci_pad_reset(k * UHCI_PORTS + p);
}
static void hc_reset(int k) {
    u32 connected[UHCI_PORTS];
    for (int p = 0; p < UHCI_PORTS; p++) {
        connected[p] = hc[k].port[p] & P_CCS;
        dev_reset(k, p);
        hc[k].port[p] = connected[p] ? P_CCS | P_CSC : 0;
    }
    hc[k].cmd = hc[k].intr = hc[k].frnum = hc[k].base = 0;
    hc[k].sts = S_HALTED, hc[k].sof = 0x40, hc[k].why = 0;
    irq(k);
}
void uhci_reset(CPU *c) {
    cpu = c;
    for (int k = 0; k < UHCI_N; k++) {
        hc[k].line = -1;
        for (int p = 0; p < UHCI_PORTS; p++) {
            if (!hc[k].dev[p].r) {
                hc[k].dev[p].r = calloc(1, sizeof(UsbRequest) + CONTROL_MAX);
                hc[k].dev[p].r1 = calloc(1, sizeof(UsbRequest) + CONTROL_MAX);
            }
            hc[k].port[p] = 0;
        }
        hc_reset(k);
    }
}

// One packet with the device; the number of bytes that went over, or NAK, STALL, GONE.
static int packet(int i, Dev *d, int pid, int ep, u8 *b, u32 n) {
    UsbRequest *r = d->r;
    if (ep) {
        r = d->r1;
        r->address = pid == 0x69 ? 0x80 | ep : ep;
        r->in = pid == 0x69, r->interrupt = 1, r->length = n > CONTROL_MAX ? CONTROL_MAX : n;
        if (pid == 0xe1) memcpy(r->data, b, r->length);
        if (!xhci_pad_transfer(i, r)) return NAK;
        if (r->code != 1) return STALL;
        if (r->in) memcpy(b, r->data, r->actual);
        return (int)r->actual;
    }
    u32 want = d->setup[6] | d->setup[7] << 8;
    if (want > CONTROL_MAX) want = CONTROL_MAX;
    if (pid == 0x2d) {
        if (n != 8) return STALL;
        memcpy(d->setup, b, 8);
        want = b[6] | b[7] << 8;
        r->address = r->interrupt = r->actual = 0;
        r->length = want > CONTROL_MAX ? CONTROL_MAX : want;
        d->off = d->stalled = 0;
        memcpy(r->setup, b, 8);
        if ((r->in = b[0] >> 7)) {
            xhci_pad_transfer(i, r);
            d->stalled = r->code != 1;
        }
        return 8;
    }
    if (d->stalled) return STALL;
    int in = d->setup[0] >> 7;
    if (pid == 0xe1) { // the data of a transfer to the device, or the end of one from it
        if (in) return (int)n;
        if (d->off + n > want) return STALL;
        memcpy(r->data + d->off, b, n);
        d->off += n;
        return (int)n;
    }
    if (in) {
        u32 left = d->off < r->actual ? r->actual - d->off : 0;
        if (n > left) n = left;
        memcpy(b, r->data + d->off, n);
        d->off += n;
        return (int)n;
    }
    if (!d->setup[0] && d->setup[1] == 5) { // SET_ADDRESS, from the next packet on
        d->addr = d->setup[2] & 127;
        return 0;
    }
    memcpy(r->setup, d->setup, 8); // the end of a transfer to the device: it happens now
    r->address = r->in = r->interrupt = 0, r->length = d->off;
    xhci_pad_transfer(i, r);
    d->stalled = r->code != 1;
    return d->stalled ? STALL : 0;
}

// Runs the TD at a. 1: done, the queue moves on to *next. 0: the queue stays here.
static int td(int k, u32 a, u32 *next, int *room, int *why) {
    u32 t[4];
    if (!rd(a, t, 16)) return *next = 1, 0;
    *next = t[0];
    if (!(t[1] & T_ACTIVE)) {
        if (t[1] & T_IOC) *why |= I_IOC; // also for one that was done before: Windows counts frames with such TDs
        return 0;
    }
    int pid = t[2] & 0xff, addr = t[2] >> 8 & 127, ep = t[2] >> 15 & 15, got = GONE;
    u32 max = (t[2] >> 21) + 1 & 0x7ff;
    u8 b[1280];
    *room -= (int)max + 16;
    if (max > sizeof b || (pid != 0x69 && pid != 0xe1 && pid != 0x2d)) got = STALL;
    else for (int p = 0; p < UHCI_PORTS; p++)
        if ((hc[k].port[p] & (P_CCS | P_PE | P_PR | P_SUSP)) == (P_CCS | P_PE) && hc[k].dev[p].addr == addr) {
            if (pid != 0x69 && max && !rd(t[3], b, max)) got = STALL;
            else got = packet(k * UHCI_PORTS + p, &hc[k].dev[p], pid, ep, b, max);
            break;
        }
    if (got == NAK) {
        if (!(t[1] & T_NAK)) t[1] |= T_NAK, wr(a + 4, &t[1], 4);
        return 0;
    }
    if (pid == 0x69 && got > 0) wr(t[3], b, (u32)got);
    hc[k].busy = hc[k].at;
    t[1] = (t[1] & ~(0x7ffu | T_ACTIVE | 0x7e0000)) | ((u32)(got < 0 ? 0 : got) - 1 & 0x7ff);
    if (got < 0) t[1] |= T_STALLED | (got == GONE ? T_TIMEOUT : 0), hc[k].sts |= S_ERR;
    wr(a + 4, &t[1], 4);
    if (t[1] & T_IOC) *why |= I_IOC;
    if (got < 0) return 0;
    if (pid == 0x69 && (u32)got < max && t[1] & T_SPD) return *why |= I_SHORT, 0;
    return 1;
}
static void frame(int k) {
    u32 link, seen[128], next;
    int why = 0, room = 1280, n = 0;
    if (!rd(hc[k].base + (hc[k].frnum & 1023) * 4, &link, 4)) return;
    for (int steps = 0; !(link & 1) && steps < 1024 && room > 0; steps++) {
        if (!(link & 2)) { // a TD outside any queue
            td(k, link & ~15u, &next, &room, &why);
            link = next;
            continue;
        }
        u32 at = link & ~15u, q[2]; // the next QH, this one's first TD
        for (int i = 0; i < n; i++)
            if (seen[i] == at) goto end; // the chain is a ring, and nothing in it got on since
        if (n == 128 || !rd(at, q, 8)) break;
        seen[n++] = at;
        link = q[0];
        while (!(q[1] & 1) && room > 0 && steps++ < 1024) {
            if (q[1] & 2) { link = q[1]; break; }
            if (!td(k, q[1] & ~15u, &next, &room, &why)) break;
            wr(at + 4, &next, 4);
            q[1] = next, n = 0;
            if (!(next & 4)) break; // the other queues first
        }
    }
end:
    if (why) hc[k].sts |= S_INT, hc[k].why |= why;
}
u64 uhci_poll(int k, int master) {
    for (int p = 0; p < UHCI_PORTS; p++) {
        int on = xhci_pad_present(k * UHCI_PORTS + p);
        if (on == !!(hc[k].port[p] & P_CCS)) continue;
        dev_reset(k, p);
        hc[k].port[p] = (hc[k].port[p] & ~(P_CCS | P_PE | P_SUSP)) | on | P_CSC | (hc[k].port[p] & P_PE ? P_PEC : 0);
        if (hc[k].cmd & EGSM) hc[k].sts |= S_RESUME; // it wakes the guest's driver
    }
    u64 now = host_ns(), n = passed(k, now);
    if (n > CATCH_UP) { // the machine was held up: the frames before these are lost
        hc[k].frnum += (u32)(n - CATCH_UP), hc[k].at += (n - CATCH_UP) * MS;
        n = CATCH_UP;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    for (; n && running(k); n--) {
        if (master) frame(k);
        hc[k].frnum = (hc[k].frnum + 1) & 0x7ff, hc[k].at += MS;
    }
    irq(k);
    if (!running(k)) return 0;
    // The guest puts work in memory without telling anyone. Every frame while there is any, else less often: a button wakes
    // the machine itself (pc_kick).
    int any = (hc[k].port[0] | hc[k].port[1]) & P_CCS;
    return now + (any && now - hc[k].busy < 50 * (u64)MS ? 1 : any ? 4 : 16) * (u64)MS;
}

u32 uhci_io(int k, u32 reg, int n, int write, u32 v) {
    if (n > 1 && reg & 1) {
        u32 x = 0;
        for (int i = 0; i < n; i++) x |= uhci_io(k, reg + i, 1, write, v >> i * 8 & 0xff) << i * 8;
        return x;
    }
    if (n == 4 && reg != 8) { // two registers at once
        if (!write) return (uhci_io(k, reg, 2, 0, 0) & 0xffff) | uhci_io(k, reg + 2, 2, 0, 0) << 16;
        uhci_io(k, reg, 2, 1, v & 0xffff), uhci_io(k, reg + 2, 2, 1, v >> 16);
        return 0;
    }
    if (!write) {
        u32 x = 0, r = reg & ~1u;
        switch (r) {
        case 0: x = hc[k].cmd; break;
        case 2: x = hc[k].sts; break;
        case 4: x = hc[k].intr; break;
        case 6: x = (hc[k].frnum + (u32)passed(k, host_ns())) & 0x7ff; break;
        case 8: x = hc[k].base; break;
        case 10: x = hc[k].base >> 16; break;
        case 12: x = hc[k].sof; break;
        case 16: case 18: x = hc[k].port[(r - 16) / 2] | P_ONE | (hc[k].port[(r - 16) / 2] & P_CCS ? P_J : 0); break;
        case 20: case 22: case 24: case 26: case 28: case 30: x = 0; break; // bit 7 clear: no such port
        }
        x >>= (reg & 1) * 8;
        return n == 1 ? x & 0xff : n == 2 ? x & 0xffff : x;
    }
    if (n == 1 && reg != 12) { // the other byte stays; bits that a 1 clears are left alone
        u32 r = reg & ~1u, old = uhci_io(k, r, 2, 0, 0);
        if (r == 2) old = 0;
        if (r == 16 || r == 18) old &= ~(u32)(P_CSC | P_PEC);
        v = reg & 1 ? (old & 0xff) | (v & 0xff) << 8 : (old & 0xff00) | (v & 0xff);
        reg = r;
    }
    switch (reg) {
    case 0: {
        if (v & HCRESET) { hc_reset(k); return 0; }
        u64 now = host_ns();
        int was = running(k);
        u32 due = (u32)passed(k, now);
        if (v & GRESET && !(hc[k].cmd & GRESET))
            for (int p = 0; p < UHCI_PORTS; p++) dev_reset(k, p), hc[k].port[p] &= ~(u32)(P_PE | P_SUSP);
        hc[k].cmd = v & 0xff;
        hc[k].sts = (hc[k].sts & ~(u32)S_HALTED) | (v & RS ? 0 : S_HALTED);
        if (was && !running(k)) hc[k].frnum = (hc[k].frnum + due) & 0x7ff; // else uhci_poll still runs them
        if (!was && running(k)) hc[k].at = hc[k].busy = now, pc_kick(); // core 0 runs the frames
        break;
    }
    case 2:
        hc[k].sts &= ~(v & 0x1f);
        if (v & S_INT) hc[k].why = 0;
        break;
    case 4: hc[k].intr = v & 15; break;
    case 6: if (!running(k)) hc[k].frnum = v & 0x7ff; break;
    case 8: hc[k].base = n == 4 ? v & ~0xfffu : (hc[k].base & 0xffff0000) | (v & 0xf000); break;
    case 10: hc[k].base = (hc[k].base & 0xffff) | v << 16; break;
    case 12: hc[k].sof = v & 0x7f; break;
    case 16: case 18: {
        int p = (int)(reg - 16) / 2;
        u32 old = hc[k].port[p], x = old & ~(v & (P_CSC | P_PEC));
        x = (x & ~(u32)(P_PE | P_RD | P_PR | P_SUSP)) | (v & (P_PE | P_RD | P_PR | P_SUSP));
        if (x & P_PR || !(x & P_CCS)) x &= ~(u32)P_PE;
        if (x & P_PR && !(old & P_PR)) dev_reset(k, p);
        hc[k].port[p] = x;
        hc[k].busy = host_ns();
        break;
    }
    }
    irq(k);
    return 0;
}

// The controllers' configuration does not survive: they are unplugged at the resume, and uhci_poll plugs them in again.
typedef struct { u32 version, cmd, sts, intr, frnum, base, sof, why, port[UHCI_PORTS]; } UhciState;
void uhci_save(Snap *s) {
    UhciState x[UHCI_N];
    memset(x, 0, sizeof x);
    for (int k = 0; k < UHCI_N; k++) {
        u32 now = (hc[k].frnum + (u32)passed(k, snap_clock)) & 0x7ff;
        x[k] = (UhciState){1, hc[k].cmd, hc[k].sts, hc[k].intr, now, hc[k].base, hc[k].sof, (u32)hc[k].why, {hc[k].port[0], hc[k].port[1]}};
    }
    SNAP_PUT(s, "uhci", x);
}
int uhci_load(Snap *s) {
    UhciState x[UHCI_N];
    if (!SNAP_GET(s, "uhci", x) || x[0].version != 1 || x[1].version != 1) return 0;
    for (int k = 0; k < UHCI_N; k++) {
        hc[k].cmd = x[k].cmd & 0xff, hc[k].sts = x[k].sts & 0x3f, hc[k].intr = x[k].intr & 15, hc[k].frnum = x[k].frnum & 0x7ff;
        hc[k].base = x[k].base & ~0xfffu, hc[k].sof = x[k].sof & 0x7f, hc[k].why = (int)x[k].why & 12;
        hc[k].at = hc[k].busy = snap_clock;
        for (int p = 0; p < UHCI_PORTS; p++) {
            u32 v = x[k].port[p];
            dev_reset(k, p);
            hc[k].port[p] = v & P_CCS ? P_CSC | (v & P_PE ? P_PEC : 0) : v & (P_CSC | P_PEC);
        }
        hc[k].line = -1;
        irq(k);
    }
    return 1;
}
