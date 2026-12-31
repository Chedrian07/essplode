// SPDX-License-Identifier: GPL-3.0-only
// make build/check_xhci && build/check_xhci
#include "../src/xhci.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/usb.h"
#include "../src/pads.h"
#include <stdlib.h>
#include <unistd.h>

static int kicks;
void pc_kick(void) { kicks++; }

// The fake backend deliberately holds interrupt reads until a report arrives.
// No guest memory access here, even for synchronous descriptor responses.
static uint64_t plugged = 0x101;
static UsbRequest *done, *waiting;
static u8 last[6], configured, idle, protocol;
uint64_t usb_connection(void) { return plugged; }
UsbRequest *usb_take(void) {
    UsbRequest *r = done;
    if (r) done = r->next;
    return r;
}
static void reply(UsbRequest *r, const void *data, unsigned n) {
    r->actual = n < r->length ? n : r->length;
    if (data && r->actual) memcpy(r->data, data, r->actual);
    r->next = done;
    done = r;
}
void usb_cancel(UsbRequest *r) {
    if (waiting == r) {
        waiting = NULL;
        r->code = 4;
        reply(r, NULL, 0);
    }
}
static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static void tablet(int x, int y, int buttons, int wheel) {
    x = clamp(x, 0, 32767), y = clamp(y, 0, 32767);
    last[0] = buttons & 31, last[1] = x, last[2] = x >> 8;
    last[3] = y, last[4] = y >> 8, last[5] = clamp(wheel, -127, 127);
    if (waiting) reply(waiting, last, 6), waiting = NULL;
}
/* the device on port 1: a boot mouse with absolute X/Y, 6-byte interrupt reports */
static const u8 dev_desc[] = {18, 1, 0, 2, 0, 0, 0, 64, 0x46, 0x53, 1, 0, 0, 1, 1, 2, 3, 1}; // VID 5346, PID 0001
static const u8 report_desc[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, // mouse application collection
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02, // 5 buttons
    0x75, 0x03, 0x95, 0x01, 0x81, 0x03, // padding to a byte
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, // absolute X, Y
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, // wheel
    0xc0};
static const u8 hid_desc[] = {9, 0x21, 0x11, 0x01, 0, 1, 0x22, sizeof(report_desc) & 0xff, sizeof(report_desc) >> 8};
static const u8 cfg_desc[] = {9, 2, 57, 0, 2, 1, 0, 0x80, 50,
                              9, 4, 0, 0, 1, 3, 1, 2, 0, // interface 0: HID, boot subclass, mouse protocol
                              9, 0x21, 0x11, 0x01, 0, 1, 0x22, 58, 0,
                              7, 5, 0x81, 3, 6, 0, 1,
                              9, 4, 1, 0, 2, 0xff, 0, 0, 0, // vendor bulk loopback
                              7, 5, 2, 2, 64, 0, 0,
                              7, 5, 0x82, 2, 64, 0, 0};
static u8 bulk[32];
static unsigned bulk_len;
void usb_submit(UsbRequest *r) {
    assert(r->connection == plugged);
    r->code = 1;
    if (r->address == 0x81) {
        assert(r->interrupt && r->in && !waiting);
        waiting = r;
        return;
    }
    if (r->address == 2) {
        assert(!r->interrupt && !r->in && r->length <= sizeof bulk);
        memcpy(bulk, r->data, bulk_len = r->length);
        return reply(r, NULL, bulk_len);
    }
    if (r->address == 0x82)
        return reply(r, bulk, bulk_len);
    assert(!r->address);
    u8 *s = r->setup;
    int val = s[2] | s[3] << 8;
    if (s[1] == 6) {
        switch (val >> 8) {
        case 1: return reply(r, dev_desc, sizeof dev_desc);
        case 2: return reply(r, cfg_desc, sizeof cfg_desc);
        case 3: {
            u8 str[64] = {4, 3, 9, 4};
            if (s[2]) {
                const char *t = s[2] == 1 ? "Superfast" : s[2] == 2 ? "Superfast HID Tablet" : "0001";
                str[0] = 2 + strlen(t) * 2;
                for (int i = 0; t[i]; i++) str[2 + 2*i] = t[i];
            }
            return reply(r, str, str[0]);
        }
        case 0x21: return reply(r, hid_desc, sizeof hid_desc);
        case 0x22: return reply(r, report_desc, sizeof report_desc);
        default: r->code = 6; return reply(r, NULL, 0);
        }
    }
    switch (s[0] << 8 | s[1]) {
    case 5: break;
    case 9: configured = val; break;
    case 0x8008: return reply(r, &configured, 1);
    case 0x210a: idle = val >> 8; break;
    case 0x210b: protocol = val; break;
    case 0xa102: return reply(r, &idle, 1);
    case 0xa103: return reply(r, &protocol, 1);
    case 0xa101: return reply(r, last, 6);
    case 0x2109: assert(r->length == 6 && r->data[5] == 0xaa); break;
    default: assert(0);
    }
    reply(r, NULL, r->length);
}

static u8 ram[1 << 20];
static CPU c = {.ram = ram, .ramsize = sizeof ram};
static int line, was, messages;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void xhci_irq(int on) { // one rising edge per interrupt, as MSI in q35.c delivers it
    if (on && !was)
        messages++;
    was = line = on;
}
enum { CAP = 0, OP = 0x20, CMD = OP, STS = OP + 4, PAGE = OP + 8, DN = OP + 0x10, CRCR = OP + 0x18, DCBAAP = OP + 0x30, CONFIG = OP + 0x38, PORT0 = OP + 0x400, PORT1 = PORT0 + 16, PORT2 = PORT0 + 32 };
enum { DB0 = 0x1000, RTS = 0x2000, IMAN = RTS + 0x20, IMOD = RTS + 0x20 + 4, ERSTSZ = RTS + 0x20 + 8, ERSTBA = RTS + 0x20 + 0x10, ERDP = RTS + 0x20 + 0x18 };
enum { ERST = 0x10000, EVSEG = 0x11000, CMDRING = 0x12000, DCBA = 0x13000, OUTCTX = 0x14000, EP0RING = 0x15000, EPRING = 0x16000, INCTX = 0x17000, BUF = 0x18000, INTBUF = 0x18200 };
enum { NEV = 32, NCMD = 4, NEP = 4 };
static u32 rd(u32 r) { u32 v; xhci_mmio(r, &v, 4, 0); return v; }
static void wr(u32 r, u32 v) { xhci_mmio(r, &v, 4, 1); }
static u64 rd64(u32 r) { u64 v; xhci_mmio(r, &v, 8, 0); return v; }
static void wr64(u32 r, u64 v) { xhci_mmio(r, &v, 8, 1); }
static u32 g32(u64 a) { u32 v; memcpy(&v, ram + a, 4); return v; }
static u64 g64(u64 a) { u64 v; memcpy(&v, ram + a, 8); return v; }
static u16 g16(u64 a) { u16 v; memcpy(&v, ram + a, 2); return v; }
static void p32(u64 a, u32 v) { memcpy(ram + a, &v, 4); }
static void p64(u64 a, u64 v) { memcpy(ram + a, &v, 8); }

/* event ring, drained one event at a time with an ERDP/IMAN ack after each */
static int ev_idx, ev_cycle = 1, nev;
static u32 evd[4];
static int drain_one(void) {
    u64 at = EVSEG + ev_idx * 16;
    if ((int)(g32(at + 12) & 1) != ev_cycle)
        return 0;
    memcpy(evd, ram + at, 16);
    int idx = ev_idx;
    ev_idx = (ev_idx + 1) % NEV;
    if (!ev_idx)
        ev_cycle ^= 1;
    wr64(ERDP, (idx == NEV - 1 ? EVSEG : at + 16) | 8);
    wr(IMAN, 2u | 1); // re-enable, clear the pending bit
    nev++;
    return 1;
}
static void drain_all(void) {
    while (drain_one())
        ;
    assert(!line);
}
static int ev_type(void) { return evd[3] >> 10 & 63; }
static void expect_port_event_on(int port1) {
    assert(line && drain_one() && ev_type() == 34 && (int)(evd[0] >> 24) == port1);
    drain_all();
}
static void expect_port_event(void) { expect_port_event_on(1); }

/* command ring with a link TRB in its last slot, as in the skeleton test */
static int cmd_idx, cmd_cycle = 1;
static u32 cmd_extra; // extra DW3 bits for the next command (the deconfigure flag)
static u64 cmd_at;
static void post_link(u64 ring, int n, int cycle) {
    u64 at = ring + (n - 1) * 16;
    memset(ram + at, 0, 16);
    p64(at, ring); // wrap to the base, toggling the cycle
    p32(at + 12, 6 << 10 | 2 | cycle);
}
static void post_cmd(u32 type, int slot, u64 param) {
    if (cmd_idx == NCMD - 1) {
        post_link(CMDRING, NCMD, cmd_cycle);
        wr(DB0, 0);
        assert(!line && !drain_one());
        cmd_idx = 0, cmd_cycle ^= 1;
    }
    cmd_at = CMDRING + cmd_idx * 16;
    memset(ram + cmd_at, 0, 16);
    p64(cmd_at, param);
    p32(cmd_at + 12, type << 10 | (u32)slot << 24 | cmd_extra | cmd_cycle);
    cmd_extra = 0;
    cmd_idx++;
}
static u32 cmd(u32 type, int slot, u64 param, int code) {
    post_cmd(type, slot, param);
    int before = messages;
    wr(DB0, 0);
    assert(line && messages > before);
    for (;;) { // a port event may be queued ahead of the completion
        assert(drain_one());
        if (ev_type() != 34)
            break;
    }
    assert(ev_type() == 33); // command completion
    assert(evd[0] == cmd_at && !evd[1]);
    assert((int)(evd[2] >> 24) == code);
    u32 ret = evd[3] >> 24;
    drain_all();
    return ret;
}

/* EP0 control transfers over a small ring with its own link slot */
static int ep_idx, ep_cycle = 1, nxev;
static u64 ep_at[3];
static u32 xevs[8][4];
static u64 ep_put(u64 param, u32 dw2, u32 dw3) {
    if (ep_idx == NEP - 1) {
        post_link(EP0RING, NEP, ep_cycle);
        ep_idx = 0, ep_cycle ^= 1;
    }
    u64 at = EP0RING + ep_idx * 16;
    memset(ram + at, 0, 16);
    p64(at, param), p32(at + 8, dw2), p32(at + 12, dw3 | ep_cycle);
    ep_idx++;
    return at;
}
static void setup_pkt(u8 su[8], int rt, int req, int val, int idx, int len) {
    su[0] = rt, su[1] = req, su[2] = val, su[3] = val >> 8, su[4] = idx, su[5] = idx >> 8, su[6] = len, su[7] = len >> 8;
}
static void control(const u8 su[8], u64 buf, int buflen, int withdata) {
    u64 param;
    memcpy(&param, su, 8);
    ep_at[0] = ep_put(param, 8, 2 << 10 | 1 << 6); // setup, immediate data
    ep_at[1] = withdata ? ep_put(buf, buflen, 3 << 10 | 1 << 5 | ((su[0] >> 7) ? 1 << 16 : 0)) : 0;
    ep_at[2] = ep_put(0, 0, 4 << 10 | 1 << 5 | 1 << 16); // status stage (the controller ignores its direction)
    wr(DB0 + 4, 1); // slot 1 doorbell, EP0
    xhci_poll();
    nxev = 0;
    while (drain_one()) {
        assert(ev_type() == 32 && nxev < 8); // transfer events only
        memcpy(xevs[nxev++], evd, 16);
    }
    assert(!line);
}
static void xev_check(int i, u64 at, int epid, int code, u32 residual) {
    assert((xevs[i][3] >> 10 & 63) == 32);
    assert(xevs[i][0] == at && !xevs[i][1]);
    assert((int)(xevs[i][2] >> 24) == code && (xevs[i][2] & 0xffffff) == residual);
    assert((int)(xevs[i][3] >> 24) == 1 && (int)(xevs[i][3] >> 16 & 31) == epid);
}

/* interrupt-IN ring for EP1 */
static int ip_idx, ip_cycle = 1;
static u64 int_at;
static void post_int(int len) {
    memset(ram + INTBUF, 0xee, 32);
    if (ip_idx == NEP - 1) {
        post_link(EPRING, NEP, ip_cycle);
        ip_idx = 0, ip_cycle ^= 1;
    }
    int_at = EPRING + ip_idx * 16;
    memset(ram + int_at, 0, 16);
    p64(int_at, INTBUF), p32(int_at + 8, len), p32(int_at + 12, 1 << 10 | 1 << 5 | ip_cycle);
    ip_idx++;
    wr(DB0 + 4, 3); // slot 1 doorbell, EP1 IN
}
static void expect_int(int code, u32 residual) {
    assert(line && drain_one());
    assert(ev_type() == 32 && evd[0] == int_at && !evd[1]);
    assert((int)(evd[2] >> 24) == code && (evd[2] & 0xffffff) == residual);
    assert((int)(evd[3] >> 24) == 1 && (int)(evd[3] >> 16 & 31) == 3);
    drain_all();
}

/* input contexts: ICC, then slot and endpoint contexts at 32-byte stride */
static void build_ctx(u32 add) {
    memset(ram + INCTX, 0, 0x200);
    p32(INCTX + 4, add);
}
static void put_slot_ctx_at(int entries, int port1, int speed) {
    p32(INCTX + 32, (u32)speed << 20 | (u32)entries << 27);
    p32(INCTX + 32 + 4, (u32)port1 << 16);
}
static int host_rp = 2; // USB 2.0 passthrough is on root port 2; tablet is on root port 1
static void put_slot_ctx(int entries) {
    put_slot_ctx_at(entries, host_rp, 1);
}
static void put_ep_ctx(int dci, int type, int maxpkt, u64 deq) {
    u64 a = INCTX + 32 + dci * 32;
    p32(a, 0);
    p32(a + 4, (u32)maxpkt << 16 | type << 3);
    p64(a + 8, deq);
    p32(a + 16, 8);
}

static void trb(u64 at, u64 param, u32 n, u32 flags) {
    p64(at, param);
    p32(at + 8, n);
    p32(at + 12, flags | 1);
}
// The host passthrough device's interrupt endpoint (slot 1, EP1 IN), across a halt and a Stop Endpoint.
static void test_halted(void) {
    post_int(6);
    assert(waiting);
    wr(CMD, 0); // the controller stops, then the transfer ends
    tablet(1, 2, 0, 0);
    xhci_poll();
    assert(!done && !line && !drain_one());
    wr(CMD, 1 | 4);
    post_int(6); // the endpoint must not keep the freed request
    assert(waiting);
    tablet(3, 4, 0, 0);
    xhci_poll();
    expect_int(1, 0);
}
static void test_stop_restart(void) {
    post_int(6);
    assert(waiting);
    u64 at = int_at | (g32(int_at + 12) & 1);
    cmd_extra = 3 << 16;
    post_cmd(15, 1, 0); // Stop Endpoint: nothing has moved, so the dequeue pointer is still on the TD
    wr(DB0, 0);
    assert(drain_one() && ev_type() == 32 && evd[0] == int_at && evd[2] >> 24 == 26);
    assert(drain_one() && ev_type() == 33 && evd[2] >> 24 == 1);
    drain_all();
    assert((g32(OUTCTX + 3 * 32) & 7) == 3 && g64(OUTCTX + 3 * 32 + 8) == at);
    xhci_poll(); // takes the cancelled request back
    assert(!waiting && !done);
    wr(DB0 + 4, 3); // a restart with no Set TR Dequeue Pointer
    assert(waiting);
    tablet(5, 6, 0, 0);
    xhci_poll();
    expect_int(1, 0);
}
static void test_bulk(void) {
    enum { OUT = 0x19000, IN = 0x1a000, LINK = 0x1b000 };
    const u64 cookie = 0x123456789abcdef0ull;
    build_ctx(1 | 1 << 4 | 1 << 5);
    put_slot_ctx(5);
    put_ep_ctx(4, 2, 64, OUT | 1);
    put_ep_ctx(5, 6, 64, IN | 1);
    cmd(12, 1, INCTX, 1);

    // The producer publishes only part of a scatter/gather TD at first.
    memcpy(ram + BUF, "test", 4);
    trb(OUT, BUF, 4, 1 << 10 | 16);
    trb(OUT + 16, LINK, 0, 6 << 10 | 16);
    wr(DB0 + 4, 4);
    assert(!done && !line && g64(OUTCTX + 4 * 32 + 8) == (OUT | 1));
    trb(LINK, 0x6261, 2, 1 << 10 | 64 | 16);
    trb(LINK + 16, cookie, 0, 7 << 10 | 32);
    wr(DB0 + 4, 4);
    assert(done && !line && bulk_len == 6 && !memcmp(bulk, "testab", 6));
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && (evd[3] & 4));
    assert(evd[0] == (u32)cookie && evd[1] == cookie >> 32 && evd[2] == (1 << 24 | 6));

    memset(ram + BUF, 0xee, 32);
    trb(IN, BUF, 2, 1 << 10 | 16);
    trb(IN + 16, BUF + 16, 8, 1 << 10 | 4 | 32);
    wr(DB0 + 4, 5);
    assert(ram[BUF] == 0xee && done);
    xhci_poll();
    assert(drain_one() && evd[0] == IN + 16 && evd[2] == (13 << 24 | 4));
    assert(!memcmp(ram + BUF, "te", 2) && !memcmp(ram + BUF + 16, "stab", 4) && ram[BUF + 20] == 0xee);

    // Reject overflow before handing a pointer to the backend.
    trb(IN + 32, ~1ull, 8, 1 << 10 | 32);
    wr(DB0 + 4, 5);
    assert(!done && drain_one() && evd[2] >> 24 == 5);
    cmd_extra = 5 << 16;
    cmd(14, 1, 0, 1);
    cmd_extra = 5 << 16;
    cmd(16, 1, (IN + 48) | 1, 1);
    trb(IN + 48, BUF, 6, 1 << 10 | 32);
    wr(DB0 + 4, 5);
    xhci_poll();
    assert(drain_one() && evd[2] == 1 << 24 && !memcmp(ram + BUF, "testab", 6));
    cmd_extra = 5 << 16;
    cmd(15, 1, 0, 1);
    assert((g32(OUTCTX + 5 * 32) & 7) == 3);
}

static void test_tablet(void) {
    u8 su[8];
    setup_pkt(su, 0x80, 6, 0x0200, 0, 34);
    kicks = 0;
    control(su, BUF, 34, 1);
    assert(kicks);
    assert(nxev == 2 && g16(BUF + 2) == 34 && ram[BUF + 14] == 3);
    assert(ram[BUF + 29] == 0x81 && g16(BUF + 31) == 6);
    int len = g16(BUF + 25);
    setup_pkt(su, 0x81, 6, 0x2200, 0, len);
    control(su, BUF, len, 1);
    assert(nxev == 2 && len > 40 && ram[BUF + len - 1] == 0xc0);
    assert(ram[BUF + 40] == 0x26 && g16(BUF + 41) == 32767);
    setup_pkt(su, 0, 9, 1, 0, 0);
    control(su, BUF, 0, 0);
    xhci_poll();
    assert(!xhci_tablet_active()); // EP1 IN not configured yet
    build_ctx(1 | 1 << 3);
    put_slot_ctx(3);
    put_ep_ctx(3, 7, 6, EPRING | 1);
    cmd(12, 1, INCTX, 1);
    assert(xhci_tablet_active()); // both SET_CONFIGURATION and EP1 IN active
    setup_pkt(su, 0x80, 8, 0, 0, 1); // GET_CONFIGURATION
    control(su, BUF, 1, 1);
    assert(nxev == 2 && ram[BUF] == 1);
    setup_pkt(su, 0x21, 10, 7 << 8, 0, 0); // SET_IDLE
    control(su, BUF, 0, 0);
    assert(nxev == 1);
    setup_pkt(su, 0xa1, 2, 0, 0, 1);
    control(su, BUF, 1, 1);
    assert(nxev == 2 && ram[BUF] == 7);
    kicks = 0;
    post_int(6);
    xhci_poll();
    assert(!kicks && !line && !waiting);
    xhci_pointer(1, 2, 801, 601, -1, 0); // superseded motion
    xhci_pointer(400, 300, 801, 601, -1, 0);
    xhci_poll();
    expect_int(1, 0);
    assert(g16(INTBUF + 1) == 16384 && g16(INTBUF + 3) == 16384);
    xhci_pointer(999, -1, 800, 600, 7, -2);
    xhci_pointer(0, 0, 0, 0, 0, 0);
    for (int i = 0; i < 2; i++) {
        post_int(6);
        xhci_poll();
        expect_int(1, 0);
        assert(ram[INTBUF] == (i ? 0 : 7) && (s8)ram[INTBUF + 5] == (i ? 0 : -2));
        assert(g16(INTBUF + 1) == 32767 && !g16(INTBUF + 3));
    }
    xhci_pointer(2, 3, 8, 8, 1, 4);
    xhci_pointer(0, 0, 0, 0, 0, 0);
    kicks = 0;
    post_int(6);
    assert(kicks);
    u64 first = int_at;
    post_int(6);
    p64(int_at, INTBUF + 8);
    xhci_poll(); // both TRBs complete in one poll
    assert(drain_one() && ev_type() == 32 && evd[0] == first && evd[2] == 1 << 24);
    assert(drain_one() && ev_type() == 32 && evd[0] == int_at && evd[2] == 1 << 24);
    assert(ram[INTBUF] == 1 && ram[INTBUF + 5] == 4 && !ram[INTBUF + 8]);
    setup_pkt(su, 0xa1, 1, 0x0100, 0, 6); // GET_REPORT, wheel is relative
    control(su, BUF, 6, 1);
    assert(nxev == 2 && !memcmp(ram + BUF, ram + INTBUF + 8, 6));

    wr(PORT0, 1 << 4);
    expect_port_event();
    assert(!xhci_tablet_active());
    setup_pkt(su, 0x80, 8, 0, 0, 1);
    control(su, BUF, 1, 1);
    assert(nxev == 2 && !ram[BUF]);
    post_int(6);
    xhci_poll();
    expect_int(6, 6); // unconfigured interrupt IN stalls

    setup_pkt(su, 0, 9, 1, 0, 0);
    control(su, BUF, 0, 0);
    cmd(17, 1, 0, 1);
    assert(!xhci_tablet_active());
    setup_pkt(su, 0x80, 8, 0, 0, 1);
    control(su, BUF, 1, 1);
    assert(nxev == 2 && !ram[BUF]);

    setup_pkt(su, 0, 9, 1, 0, 0);
    control(su, BUF, 0, 0);
    build_ctx(1 | 1 << 3);
    put_slot_ctx(3);
    memset(ram + EPRING, 0, NEP * 16);
    ip_idx = 0, ip_cycle = 1;
    put_ep_ctx(3, 7, 6, EPRING | 1);
    cmd(12, 1, INCTX, 1);
    assert(xhci_tablet_active());
    post_int(6);
    xhci_pointer(1, 1, 2, 2, 7, 1);
    char path[] = "/tmp/check_xhci.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *snap = snap_create(path);
    assert(snap);
    xhci_save(snap);
    assert(!snap_close(snap));
    snap = snap_open(path);
    assert(snap);
    unlink(path);
    assert(xhci_load(snap) == 1);
    assert(!snap_close(snap));
    assert(!xhci_tablet_active());
    xhci_poll();
    expect_port_event();
    xhci_poll();
    assert(!(rd(PORT0) & 1) && (rd(PORT0) & 1 << 17) && ram[INTBUF] == 0xee);
    cmd_extra = 3 << 16;
    cmd(15, 1, 0, 1);
    cmd(10, 1, 0, 1);
    wr(PORT0, 1 << 17);
    xhci_poll();
    expect_port_event();
    assert((rd(PORT0) & 3) == 1 && (rd(PORT0) & 1 << 17));

    wr(PORT0, 1 << 17 | 1 << 4);
    expect_port_event();
    assert(cmd(9, 0, 0, 1) == 1);
    memset(ram + EP0RING, 0, NEP * 16);
    ep_idx = 0, ep_cycle = 1;
    build_ctx(3);
    put_slot_ctx(1);
    put_ep_ctx(1, 4, 64, EP0RING | 1);
    cmd(11, 1, INCTX, 1);
    setup_pkt(su, 0xa1, 1, 0x0100, 0, 6);
    control(su, BUF, 6, 1);
    assert(nxev == 2 && !memcmp(ram + BUF, (u8[6]){0}, 6));
    setup_pkt(su, 0, 9, 1, 0, 0);
    control(su, BUF, 0, 0);
    build_ctx(1 | 1 << 3);
    put_slot_ctx(3);
    put_ep_ctx(3, 7, 6, (EPRING + 16) | 1);
    cmd(12, 1, INCTX, 1);
    post_int(6);
    xhci_poll();
    assert(!line && !drain_one()); // no stale input
    assert(xhci_tablet_active());
    xhci_reset(&c); // cancel a pending interrupt without touching the host backend
    assert(!xhci_tablet_active());
    puts("xhci tablet ok");
}

static void check_snap_refusal(void) {
    // Missing, wrong-sized legacy "xhci", truncated "xhci2", and wrong-version "xhci2" must be refused by both xhci_snap_ok and xhci_load.
    int active_before = xhci_tablet_active();
    char path[] = "/tmp/check_xhci_badlen.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(path);
    assert(s);
    u8 bad_old[16] = {0};
    snap_put(s, "xhci", bad_old, sizeof bad_old);
    assert(!snap_close(s));
    s = snap_open(path);
    assert(s);
    unlink(path);
    assert(xhci_snap_ok(s) == 0);
    assert(xhci_load(s) == 0);
    assert(!snap_close(s));
    assert(xhci_tablet_active() == active_before);

    char path2[] = "/tmp/check_xhci_ver.XXXXXX";
    fd = mkstemp(path2);
    assert(fd >= 0);
    close(fd);
    s = snap_create(path2);
    assert(s);
    u8 bad_ver[512] = {0};
    u32 ver = 1;
    memcpy(bad_ver, &ver, 4);
    snap_put(s, "xhci2", bad_ver, sizeof bad_ver);
    assert(!snap_close(s));
    s = snap_open(path2);
    assert(s);
    unlink(path2);
    assert(xhci_snap_ok(s) == 0);
    assert(xhci_load(s) == 0);
    assert(!snap_close(s));
    assert(xhci_tablet_active() == active_before);

    char path3[] = "/tmp/check_xhci_trunc.XXXXXX";
    fd = mkstemp(path3);
    assert(fd >= 0);
    close(fd);
    s = snap_create(path3);
    assert(s);
    u32 ver2 = 2;
    snap_put(s, "xhci2", &ver2, sizeof ver2);
    assert(!snap_close(s));
    s = snap_open(path3);
    assert(s);
    unlink(path3);
    assert(xhci_snap_ok(s) == 0);
    assert(xhci_load(s) == 0);
    assert(!snap_close(s));
    assert(xhci_tablet_active() == active_before);

    char path4[] = "/tmp/check_xhci_empty.XXXXXX";
    fd = mkstemp(path4);
    assert(fd >= 0);
    close(fd);
    s = snap_create(path4);
    assert(s);
    assert(!snap_close(s));
    s = snap_open(path4);
    assert(s);
    unlink(path4);
    assert(xhci_snap_ok(s) == 0);
    assert(xhci_load(s) == 0);
    assert(!snap_close(s));
    assert(xhci_tablet_active() == active_before);
}

// Exact legacy single-connection "xhci" snapshot layout (pre-xhci2).
static void control_slot(int slot, u64 ring, int *idx, int *cyc, const u8 su[8], u64 buf, int buflen, int withdata);
typedef struct {
    u32 status, usb_cmd, dnctrl, config, portsc[4], portpmsc[4], porthlpr[4];
    u64 cmd_base, cmd_ptr, dcbaap, erstba, erdp, connection;
    int cmd_cycle, running, ev_cycle, ev_pending;
    u32 iman_ip, iman_ie, imod, erstsz, ehb, ev_seg, ev_off;
    int used[XHCI_SLOTS + 1], state[XHCI_SLOTS + 1];
} LegacySnap;

static void check_legacy_and_no_tablet_snap(void) {
    // 1. Legacy "xhci" record with USB 2.0 host connection on port 1 (loaded onto a tablet-default-on controller).
    unsetenv("SF_TABLET");
    setenv("XHCI", "1", 1);
    plugged = 0;
    xhci_reset(&c);
    assert(rd(PORT0) & 1); // tablet is on before loading legacy snapshot

    memset(ram + ERST, 0, 32), memset(ram + EVSEG, 0, NEV * 16), memset(ram + CMDRING, 0, NCMD * 16);
    memset(ram + DCBA, 0, 0x100), memset(ram + OUTCTX, 0, 0x400), memset(ram + EP0RING, 0, 0x400);
    memset(ram + INCTX, 0, 0x200), memset(ram + BUF, 0, 0x200);
    p64(ERST, EVSEG); p32(ERST + 8, NEV);
    post_link(CMDRING, NCMD, 1);
    ev_idx = 0, ev_cycle = 1, cmd_idx = 0, cmd_cycle = 1, ep_idx = 0, ep_cycle = 1;

    LegacySnap l = {0};
    l.usb_cmd = 5;
    l.config = 16;
    l.cmd_base = l.cmd_ptr = CMDRING;
    l.cmd_cycle = 1;
    l.dcbaap = DCBA;
    l.erstba = ERST;
    l.erdp = EVSEG;
    l.erstsz = 1;
    l.running = 1;
    l.ev_cycle = 1;
    l.iman_ie = 1;
    l.connection = 0x101; // USB 2.0 device was on port 1 in the old build
    for (int i = 0; i < 4; i++) l.portsc[i] = (1 << 9) | (5 << 5);
    l.portsc[0] = (1 << 9) | 1 | 2 | (1 << 10);
    l.used[1] = 1, l.state[1] = 3;

    char path[] = "/tmp/check_xhci_leg.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(path);
    assert(s);
    snap_put(s, "xhci", &l, sizeof l);
    assert(!snap_close(s));
    s = snap_open(path);
    assert(s);
    unlink(path);
    assert(xhci_load(s) == 1);
    assert(!snap_close(s));
    assert(!xhci_tablet_active());
    assert(rd(CONFIG) == 16 && rd64(DCBAAP) == DCBA);
    // With host absent, port 1 shows disconnect + CSC and does NOT reconnect a tablet.
    xhci_poll();
    expect_port_event_on(1);
    assert(!(rd(PORT0) & 1) && (rd(PORT0) & (1 << 17)));
    wr(PORT0, 1 << 17);
    xhci_poll();
    assert(!(rd(PORT0) & 1) && !(rd(PORT1) & 1) && !xhci_tablet_active());
    // Re-attaching a USB 2.0 host device uses port 1 (legacy port layout), NOT port 2, and enumerates as PID 0001.
    plugged = 0x201;
    xhci_poll();
    expect_port_event_on(1);
    assert((rd(PORT0) & 1) && !(rd(PORT1) & 1) && !xhci_tablet_active());
    wr(PORT0, 1 << 17 | 1 << 4);
    expect_port_event_on(1);
    cmd(10, 1, 0, 1);
    assert(cmd(9, 0, 0, 1) == 1);
    p64(DCBA + 8, OUTCTX);
    build_ctx(3); put_slot_ctx_at(1, 1, 1); put_ep_ctx(1, 4, 64, EP0RING | 1);
    assert(cmd(11, 1, INCTX, 1) == 1);
    u8 su[8];
    setup_pkt(su, 0x80, 6, 0x0100, 0, 18);
    control_slot(1, EP0RING, &ep_idx, &ep_cycle, su, BUF, 18, 1);
    assert(nxev == 2 && g16(BUF + 8) == 0x5346 && g16(BUF + 10) == 1); // passthrough PID 0001, NOT tablet 0002
    // Guest HCRST keeps tablet off and USB 2.0 host on port 1 for the rest of this resumed run.
    wr(CMD, 2);
    assert((rd(PORT0) & 1) && !(rd(PORT1) & 1) && !xhci_tablet_active());

    // Re-saving as "xhci2" preserves has_tablet=0 and legacy_ports=1 even when loaded after a tablet-on cold reset.
    char p2[] = "/tmp/check_xhci_leg2.XXXXXX";
    fd = mkstemp(p2);
    assert(fd >= 0);
    close(fd);
    s = snap_create(p2);
    assert(s);
    xhci_save(s);
    assert(!snap_close(s));
    plugged = 0x301;
    xhci_reset(&c); // cold boot brings tablet back on port 1
    assert((rd(PORT0) & 1) && (rd(PORT1) & 1));
    s = snap_open(p2);
    assert(s);
    unlink(p2);
    assert(xhci_load(s) == 1);
    assert(!snap_close(s));
    xhci_poll();
    assert(!(rd(PORT0) & 1) && (rd(PORT0) & (1 << 17))); // unplugged first, though the device is still there
    wr(PORT0, 1 << 17);
    xhci_poll();
    assert((rd(PORT0) & 1) && !(rd(PORT1) & 1) && !xhci_tablet_active());

    // 2. Legacy "xhci" record with SuperSpeed connection on port 3, tablet stays off.
    memset(&l, 0, sizeof l);
    l.usb_cmd = 5; l.config = 16; l.cmd_base = l.cmd_ptr = CMDRING; l.cmd_cycle = 1;
    l.dcbaap = DCBA; l.erstba = ERST; l.erdp = EVSEG; l.erstsz = 1; l.running = 1; l.ev_cycle = 1; l.iman_ie = 1;
    l.connection = 0x404; // SuperSpeed on port 3
    for (int i = 0; i < 4; i++) l.portsc[i] = (1 << 9) | (5 << 5);
    ev_idx = 0, ev_cycle = 1;
    memset(ram + EVSEG, 0, NEV * 16);
    plugged = 0x404;
    xhci_reset(&c);
    char p3[] = "/tmp/check_xhci_lss.XXXXXX";
    fd = mkstemp(p3);
    assert(fd >= 0);
    close(fd);
    s = snap_create(p3);
    assert(s);
    snap_put(s, "xhci", &l, sizeof l);
    assert(!snap_close(s));
    s = snap_open(p3);
    assert(s);
    unlink(p3);
    assert(xhci_load(s) == 1);
    assert(!snap_close(s));
    xhci_poll();
    expect_port_event_on(3);
    assert(!(rd(PORT2) & 1));
    wr(PORT2, 1 << 17);
    xhci_poll();
    expect_port_event_on(3);
    assert(!(rd(PORT0) & 1) && !(rd(PORT1) & 1) && (rd(PORT2) & 3) == 3 && !xhci_tablet_active());

    // 3. "xhci2" round trip WITHOUT tablet (SF_TABLET=0): tablet stays off and USB 2.0 host stays on port 2.
    setenv("SF_TABLET", "0", 1);
    plugged = 0x501;
    ev_idx = 0, ev_cycle = 1;
    memset(ram + EVSEG, 0, NEV * 16);
    xhci_reset(&c);
    assert(!(rd(PORT0) & 1) && (rd(PORT1) & 1));
    wr(ERSTSZ, 1); wr64(ERSTBA, ERST); wr64(ERDP, EVSEG); wr(IMAN, 2);
    wr(CONFIG, 16); wr64(DCBAAP, DCBA); wr64(CRCR, CMDRING | 1);
    wr(CMD, 1 | 4);
    xhci_poll();
    expect_port_event_on(2);
    char p4[] = "/tmp/check_xhci_notab.XXXXXX";
    fd = mkstemp(p4);
    assert(fd >= 0);
    close(fd);
    s = snap_create(p4);
    assert(s);
    xhci_save(s);
    assert(!snap_close(s));
    unsetenv("SF_TABLET"); // simulate resuming on default-tablet build
    xhci_reset(&c);
    assert((rd(PORT0) & 1) && (rd(PORT1) & 1));
    s = snap_open(p4);
    assert(s);
    unlink(p4);
    assert(xhci_load(s) == 1);
    assert(!snap_close(s));
    xhci_poll();
    assert(!(rd(PORT1) & 1) && (rd(PORT1) & (1 << 17)));
    wr(PORT1, 1 << 17);
    xhci_poll();
    assert(!(rd(PORT0) & 1) && (rd(PORT1) & 1) && !xhci_tablet_active()); // port 1 empty, host on port 2

    // Next cold boot gets the tablet back on port 1.
    plugged = 0;
    xhci_reset(&c);
    assert((rd(PORT0) & 1) && !(rd(PORT1) & 1));
}

static void control_slot(int slot, u64 ring, int *idx, int *cyc, const u8 su[8], u64 buf, int buflen, int withdata) {
    u64 param;
    memcpy(&param, su, 8);
    if (*idx == NEP - 1) { post_link(ring, NEP, *cyc); *idx = 0; *cyc ^= 1; }
    ep_at[0] = ring + *idx * 16;
    memset(ram + ep_at[0], 0, 16);
    p64(ep_at[0], param), p32(ep_at[0] + 8, 8), p32(ep_at[0] + 12, 2 << 10 | 1 << 6 | *cyc);
    (*idx)++;
    if (withdata) {
        if (*idx == NEP - 1) { post_link(ring, NEP, *cyc); *idx = 0; *cyc ^= 1; }
        ep_at[1] = ring + *idx * 16;
        memset(ram + ep_at[1], 0, 16);
        p64(ep_at[1], buf), p32(ep_at[1] + 8, buflen), p32(ep_at[1] + 12, 3 << 10 | 1 << 5 | ((su[0] >> 7) ? 1 << 16 : 0) | *cyc);
        (*idx)++;
    } else ep_at[1] = 0;
    if (*idx == NEP - 1) { post_link(ring, NEP, *cyc); *idx = 0; *cyc ^= 1; }
    ep_at[2] = ring + *idx * 16;
    memset(ram + ep_at[2], 0, 16);
    p64(ep_at[2], 0), p32(ep_at[2] + 8, 0), p32(ep_at[2] + 12, 4 << 10 | 1 << 5 | 1 << 16 | *cyc);
    (*idx)++;
    wr(DB0 + slot * 4, 1);
    xhci_poll();
    nxev = 0;
    while (drain_one()) {
        assert(ev_type() == 32 && nxev < 8);
        memcpy(xevs[nxev++], evd, 16);
    }
    assert(!line);
}

static void test_both(void) {
    enum { OUTCTX2 = 0x14400, EP0RING2 = 0x15400, EPRING2 = 0x16400, INTBUF2 = 0x18300, BULKOUT2 = 0x19400, BULKIN2 = 0x1a400 };
    unsetenv("SF_TABLET"); // default on whenever XHCI=1
    setenv("XHCI", "1", 1);
    plugged = 0x101;
    waiting = done = NULL;
    ev_idx = 0, ev_cycle = 1, cmd_idx = 0, cmd_cycle = 1;
    ep_idx = 0, ep_cycle = 1, ip_idx = 0, ip_cycle = 1;
    xhci_reset(&c);
    u32 connected = (1 << 17) | (1 << 10) | (1 << 9) | (7 << 5) | 1;
    assert(rd(PORT0) == connected);     // port 1: virtual tablet
    assert(rd(PORT1) == connected);     // port 2: USB 2.0 passthrough
    assert(!(rd(PORT2) & 1));           // port 3: empty (USB 3.0 passthrough)
    assert(!(rd(PORT0 + 48) & 1));      // port 4: empty
    assert(!xhci_tablet_active());

    memset(ram + ERST, 0, 32), memset(ram + EVSEG, 0, NEV * 16), memset(ram + CMDRING, 0, NCMD * 16);
    memset(ram + DCBA, 0, 0x100), memset(ram + OUTCTX, 0, 0x800), memset(ram + EP0RING, 0, 0x800);
    memset(ram + EPRING, 0, 0x800), memset(ram + INCTX, 0, 0x200), memset(ram + BUF, 0, 0x400);
    p64(ERST, EVSEG); p32(ERST + 8, NEV);
    post_link(CMDRING, NCMD, 1);
    wr(ERSTSZ, 1); wr64(ERSTBA, ERST); wr64(ERDP, EVSEG); wr(IMAN, 2);
    wr(CONFIG, 16); wr64(DCBAAP, DCBA); wr64(CRCR, CMDRING | 1);
    wr(CMD, 1 | 4);
    xhci_poll();
    assert(line && drain_one() && ev_type() == 34 && (evd[0] >> 24) == 1);
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 2);
    drain_all();

    wr(PORT0, 1 << 17 | 1 << 9 | 1 << 4);
    expect_port_event_on(1);
    wr(PORT1, 1 << 17 | 1 << 9 | 1 << 4);
    expect_port_event_on(2);

    // Slot 1 = tablet on port 1; Slot 2 = fake passthrough on port 2.
    assert(cmd(9, 0, 0, 1) == 1);
    assert(cmd(9, 0, 0, 1) == 2);
    p64(DCBA + 8, OUTCTX);
    p64(DCBA + 16, OUTCTX2);

    build_ctx(3); put_slot_ctx_at(1, 1, 1); put_ep_ctx(1, 4, 64, EP0RING | 1);
    assert(cmd(11, 1, INCTX, 1) == 1);
    build_ctx(3); put_slot_ctx_at(1, 2, 1); put_ep_ctx(1, 4, 64, EP0RING2 | 1);
    assert(cmd(11, 2, INCTX, 1) == 2);

    // Slot 3 cannot bind to already-occupied port 1 or port 2, or empty port 3.
    assert(cmd(9, 0, 0, 1) == 3);
    p64(DCBA + 24, OUTCTX2);
    build_ctx(3); put_slot_ctx_at(1, 1, 1); put_ep_ctx(1, 4, 64, EP0RING2 | 1);
    cmd(11, 3, INCTX, 5);
    build_ctx(3); put_slot_ctx_at(1, 2, 1); put_ep_ctx(1, 4, 64, EP0RING2 | 1);
    cmd(11, 3, INCTX, 5);
    build_ctx(3); put_slot_ctx_at(1, 3, 4); put_ep_ctx(1, 4, 64, EP0RING2 | 1);
    cmd(11, 3, INCTX, 5);
    cmd(10, 3, 0, 1);

    // Verify each slot sees its own device descriptor.
    u8 su[8];
    int ep2_idx = 0, ep2_cyc = 1;
    setup_pkt(su, 0x80, 6, 0x0100, 0, 18);
    control_slot(1, EP0RING, &ep_idx, &ep_cycle, su, BUF, 18, 1);
    assert(nxev == 2 && g16(BUF + 8) == 0x5346 && g16(BUF + 10) == 2); // virtual tablet PID 0002
    control_slot(2, EP0RING2, &ep2_idx, &ep2_cyc, su, BUF, 18, 1);
    assert(nxev == 2 && g16(BUF + 8) == 0x5346 && g16(BUF + 10) == 1); // fake passthrough PID 0001

    // Configure both devices: slot 1 EP1 IN, slot 2 EP1 IN + bulk EP2 OUT/IN.
    setup_pkt(su, 0, 9, 1, 0, 0);
    control_slot(1, EP0RING, &ep_idx, &ep_cycle, su, BUF, 0, 0);
    assert(!xhci_tablet_active());
    build_ctx(1 | 1 << 3); put_slot_ctx_at(3, 1, 1); put_ep_ctx(3, 7, 6, EPRING | 1);
    cmd(12, 1, INCTX, 1);
    assert(xhci_tablet_active());

    control_slot(2, EP0RING2, &ep2_idx, &ep2_cyc, su, BUF, 0, 0);
    build_ctx(1 | 1 << 3 | 1 << 4 | 1 << 5);
    put_slot_ctx_at(5, 2, 1);
    put_ep_ctx(3, 7, 6, EPRING2 | 1);
    put_ep_ctx(4, 2, 64, BULKOUT2 | 1);
    put_ep_ctx(5, 6, 64, BULKIN2 | 1);
    cmd(12, 2, INCTX, 1);

    // Concurrent tablet report (slot 1), host interrupt (slot 2), and host bulk loopback (slot 2).
    memset(ram + INTBUF, 0xaa, 16);
    memset(ram + INTBUF2, 0xbb, 16);
    post_int(6);
    trb(EPRING2, INTBUF2, 6, 1 << 10 | 32);
    wr(DB0 + 8, 3); // slot 2 EP1 IN
    assert(waiting);

    xhci_pointer(400, 300, 801, 601, 1, 0);
    tablet(1111, 2222, 2, 3);
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && (evd[3] >> 24) == 1 && (evd[3] >> 16 & 31) == 3);
    assert(drain_one() && ev_type() == 32 && (evd[3] >> 24) == 2 && (evd[3] >> 16 & 31) == 3);
    drain_all();
    assert(ram[INTBUF] == 1 && g16(INTBUF + 1) == 16384 && g16(INTBUF + 3) == 16384);
    assert(ram[INTBUF2] == 2 && g16(INTBUF2 + 1) == 1111 && g16(INTBUF2 + 3) == 2222 && ram[INTBUF2 + 5] == 3);

    memcpy(ram + BUF, "dual!", 5);
    trb(BULKOUT2, BUF, 5, 1 << 10 | 32);
    wr(DB0 + 8, 4);
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && (evd[3] >> 24) == 2 && bulk_len == 5 && !memcmp(bulk, "dual!", 5));
    drain_all();
    memset(ram + BUF, 0, 8);
    trb(BULKIN2, BUF, 5, 1 << 10 | 32);
    wr(DB0 + 8, 5);
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && (evd[3] >> 24) == 2 && !memcmp(ram + BUF, "dual!", 5));
    drain_all();

    // A port reset takes a waiting interrupt read back off the tablet instead of stalling the endpoint.
    post_int(6);
    xhci_poll();
    assert(!line);
    wr(PORT0, 1 << 4);
    xhci_poll();
    expect_port_event_on(1); // and no transfer event
    assert((g32(OUTCTX + 3 * 32) & 7) == 1 && g64(OUTCTX + 3 * 32 + 8) == (int_at | ip_cycle));
    setup_pkt(su, 0, 9, 1, 0, 0);
    control_slot(1, EP0RING, &ep_idx, &ep_cycle, su, BUF, 0, 0);
    wr(DB0 + 4, 3); // the same TD runs once the tablet is configured again
    xhci_pointer(0, 0, 801, 601, 1, 0);
    xhci_poll();
    expect_int(1, 0);

    // Port 2 reset and slot 2 Reset Device must NOT reset the tablet on port 1.
    wr(PORT1, 1 << 4);
    expect_port_event_on(2);
    assert(xhci_tablet_active());
    cmd(17, 2, 0, 1); // drops slot 2 EP1..EP31 while leaving slot 1 active
    assert(xhci_tablet_active());

    // Reconfigure slot 2 EP1 IN, then hot detach host device on port 2 while tablet stays active on port 1.
    build_ctx(1 | 1 << 3);
    put_slot_ctx_at(3, 2, 1);
    put_ep_ctx(3, 7, 6, (EPRING2 + 16) | 1);
    cmd(12, 2, INCTX, 1);
    trb(EPRING2 + 16, INTBUF2, 6, 1 << 10 | 32);
    wr(DB0 + 8, 3);
    assert(waiting);
    plugged = 0;
    xhci_poll();
    assert(!waiting && !(rd(PORT1) & 1) && (rd(PORT1) & 1 << 17));
    assert((rd(PORT0) & 3) == 3 && xhci_tablet_active());
    assert(drain_one() && ev_type() == 32 && (evd[3] >> 24) == 2 && (evd[2] >> 24) == 4);
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 2);
    drain_all();
    wr(PORT1, 1 << 17);
    cmd(10, 2, 0, 1);

    // Tablet still delivers reports after host detach.
    post_int(6);
    xhci_pointer(0, 0, 801, 601, 4, 0);
    xhci_poll();
    expect_int(1, 0);
    assert(ram[INTBUF] == 4 && !g16(INTBUF + 1) && !g16(INTBUF + 3));

    // Hot attach SuperSpeed host device on port 3 while tablet stays active on port 1.
    plugged = 0x204;
    xhci_poll();
    expect_port_event_on(3);
    assert((rd(PORT2) & 3) == 3 && (rd(PORT2) >> 10 & 15) == 4);
    assert((rd(PORT0) & 3) == 3 && xhci_tablet_active());
    assert(cmd(9, 0, 0, 1) == 2);
    build_ctx(3); put_slot_ctx_at(1, 3, 4); put_ep_ctx(1, 4, 64, (EP0RING2 + 0x100) | 1);
    assert(cmd(11, 2, INCTX, 1) == 2);
    ep2_idx = 0, ep2_cyc = 1;
    memset(ram + EP0RING2 + 0x100, 0, 0x100);
    setup_pkt(su, 0x80, 6, 0x0100, 0, 18);
    control_slot(2, EP0RING2 + 0x100, &ep2_idx, &ep2_cyc, su, BUF, 18, 1);
    assert(nxev == 2 && g16(BUF + 10) == 1 && xhci_tablet_active());

    // Direct switch from USB 3.0 (port 3) to USB 2.0 (port 2) leaves port 1 untouched.
    plugged = 0x301;
    xhci_poll();
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 2);
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 3);
    drain_all();
    assert((rd(PORT1) & 1) && !(rd(PORT2) & 1) && (rd(PORT0) & 3) == 3 && xhci_tablet_active());
    cmd(10, 2, 0, 1);
    wr(PORT2, 1 << 17);
    wr(PORT1, 1 << 17 | 1 << 4);
    expect_port_event_on(2);
    assert(cmd(9, 0, 0, 1) == 2);
    build_ctx(3); put_slot_ctx_at(1, 2, 1); put_ep_ctx(1, 4, 64, (EP0RING2 + 0x200) | 1);
    assert(cmd(11, 2, INCTX, 1) == 2);
    // Configure bulk EP2 OUT/IN (DCI 4, 5) on slot 2 so post-restore CMD_STOP_EP tests non-1/3 DCIs.
    build_ctx(1 | 1 << 4 | 1 << 5);
    put_slot_ctx_at(5, 2, 1);
    put_ep_ctx(4, 2, 64, (BULKOUT2 + 0x100) | 1);
    put_ep_ctx(5, 6, 64, (BULKIN2 + 0x100) | 1);
    cmd(12, 2, INCTX, 1);

    // Snapshot round trip with tablet (slot 1, port 1) and host device (slot 2, port 2).
    check_snap_refusal();
    char path[] = "/tmp/check_xhci_both.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *snap = snap_create(path);
    assert(snap);
    xhci_save(snap);
    assert(!snap_close(snap));
    plugged = 0; // host device absent on restore
    snap = snap_open(path);
    assert(snap);
    unlink(path);
    assert(xhci_snap_ok(snap) == 1);
    assert(xhci_load(snap) == 1);
    assert(!snap_close(snap));
    assert(!xhci_tablet_active());
    xhci_poll();
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 1);
    assert(drain_one() && ev_type() == 34 && (evd[0] >> 24) == 2);
    drain_all();
    assert(!(rd(PORT0) & 1) && (rd(PORT0) & 1 << 17));
    assert(!(rd(PORT1) & 1) && (rd(PORT1) & 1 << 17));

    // Guest tears down detached slots (including bulk DCI 4 and 5 on slot 2), clears port 1 CSC -> tablet reconnects.
    cmd_extra = 3 << 16; cmd(15, 1, 0, 1); cmd(10, 1, 0, 1);
    cmd_extra = 4 << 16; cmd(15, 2, 0, 1);
    cmd_extra = 5 << 16; cmd(15, 2, 0, 1);
    cmd_extra = 1 << 16; cmd(15, 2, 0, 1); cmd(10, 2, 0, 1);
    wr(PORT1, 1 << 17);
    wr(PORT0, 1 << 17);
    xhci_poll();
    expect_port_event_on(1);
    assert((rd(PORT0) & 1) && !(rd(PORT1) & 1) && !xhci_tablet_active());

    // Re-enumerate tablet on port 1; confirm active flag returns and host can replug on port 2.
    wr(PORT0, 1 << 17 | 1 << 4);
    expect_port_event_on(1);
    assert(cmd(9, 0, 0, 1) == 1);
    memset(ram + EP0RING, 0, NEP * 16); ep_idx = 0, ep_cycle = 1;
    build_ctx(3); put_slot_ctx_at(1, 1, 1); put_ep_ctx(1, 4, 64, EP0RING | 1);
    cmd(11, 1, INCTX, 1);
    setup_pkt(su, 0, 9, 1, 0, 0);
    control_slot(1, EP0RING, &ep_idx, &ep_cycle, su, BUF, 0, 0);
    memset(ram + EPRING, 0, NEP * 16); ip_idx = 0, ip_cycle = 1;
    build_ctx(1 | 1 << 3); put_slot_ctx_at(3, 1, 1); put_ep_ctx(3, 7, 6, EPRING | 1);
    cmd(12, 1, INCTX, 1);
    assert(xhci_tablet_active());
    plugged = 0x401;
    xhci_poll();
    expect_port_event_on(2);
    assert((rd(PORT0) & 3) == 3 && (rd(PORT1) & 1) && xhci_tablet_active());
    // Unplugged and plugged in again between polls: the guest sees the port empty until it acknowledges.
    plugged = 0x501;
    xhci_poll();
    expect_port_event_on(2);
    xhci_poll();
    assert(!(rd(PORT1) & 1) && (rd(PORT1) & 1 << 17) && !line);
    kicks = 0;
    wr(PORT1, 1 << 17);
    assert(kicks);
    xhci_poll();
    expect_port_event_on(2);
    assert(rd(PORT1) & 1);

    // Event ring overflow halts controller and must clear xhci_tablet_active().
    for (int i = 0; i < NEV + 1; i++) {
        if (cmd_idx == NCMD - 1) {
            post_link(CMDRING, NCMD, cmd_cycle);
            wr(DB0, 0);
            cmd_idx = 0, cmd_cycle ^= 1;
        }
        u64 at = CMDRING + cmd_idx * 16;
        memset(ram + at, 0, 16);
        p32(at + 12, 23 << 10 | cmd_cycle);
        cmd_idx++;
        wr(DB0, 0);
    }
    assert((rd(STS) & 1) && (rd(STS) & (1 << 12)) && !xhci_tablet_active());
    drain_all();

    check_legacy_and_no_tablet_snap();
    puts("xhci two-port ok");
}

static void test_places(void) { // pads.h: the same controller listed twice, and two controllers
    int a = 0, b = 0, c3 = 0;
    PadPlace p[XHCI_PADS] = {0};
    assert(pads_add(p, &a, 1) == 0 && pads_add(p, &b, 1) == -1);
    assert(pads_input(p, &b, 1, 0, 10) == -1);  // trembling is not input
    assert(pads_input(p, &b, 1, 1, 20) == 0);   // the listing that speaks takes the silent one's place
    assert(pads_find(p, &a) == -1);
    pads_input(p, &b, 1, 0, 30);
    assert(pads_input(p, &a, 1, 1, 5000) == 1); // the first one after all: two controllers
    pads_input(p, &a, 1, 0, 5010);
    assert(pads_input(p, &b, 1, 1, 99000) == 0 && pads_input(p, &a, 1, 1, 199000) == 1);
    pads_remove(p, &b);
    assert(pads_input(p, &a, 1, 1, 200000) == 1 && pads_input(p, &c3, 2, 1, 200001) == 0); // another kind never replaces one in use
    memset(p, 0, sizeof p);
    pads_add(p, &a, 1), pads_input(p, &a, 1, 1, 0), pads_input(p, &a, 1, 0, 100);
    assert(pads_input(p, &b, 1, 1, 1000) == 1); // at the same time: two
    pads_remove(p, &b);
    assert(pads_input(p, &b, 1, 1, 9000) == 0); // the cable went in while on Bluetooth: the same one
}
static void test_pads(void) {
    test_places();
    setenv("XHCI", "1", 1), unsetenv("SF_TABLET"), unsetenv("SF_PADS");
    plugged = 0;
    enum { PORT5 = PORT0 + 64 };
    XhciPad s = {.buttons = PAD_A | PAD_UP, .lt = 7, .rt = 255, .lx = -32768, .ly = 32767, .rx = 0x123, .ry = -2};
    xhci_pad(0, 1, NULL);
    xhci_reset(&c);
    u32 connected = (1 << 17) | (1 << 10) | (1 << 9) | (7 << 5) | 1;
    assert(rd(CAP + 4) >> 24 == 8 && rd(PORT5) == connected && !(rd(PORT5 + 16) & 1));
    p64(ERST, EVSEG); p32(ERST + 8, NEV);
    post_link(CMDRING, NCMD, 1);
    wr(ERSTSZ, 1); wr64(ERSTBA, ERST); wr64(ERDP, EVSEG); wr(IMAN, 2);
    wr(CONFIG, 16); wr64(DCBAAP, DCBA); wr64(CRCR, CMDRING | 1);
    wr(CMD, 1 | 4);
    xhci_poll();
    drain_all();
    wr(PORT5, 1 << 17 | 1 << 9 | 1 << 4);
    expect_port_event_on(5);
    assert(cmd(9, 0, 0, 1) == 1);
    p64(DCBA + 8, OUTCTX);
    build_ctx(3); put_slot_ctx_at(1, 6, 1); put_ep_ctx(1, 4, 8, EP0RING | 1);
    cmd(11, 1, INCTX, 5); // nothing on port 6
    build_ctx(3); put_slot_ctx_at(1, 5, 1); put_ep_ctx(1, 4, 8, EP0RING | 1);
    assert(cmd(11, 1, INCTX, 1) == 1);
    u8 su[8];
    setup_pkt(su, 0x80, 6, 0x0100, 0, 18);
    control(su, BUF, 18, 1);
    assert(nxev == 2 && g16(BUF + 8) == 0x045e && g16(BUF + 10) == 0x028e);
    setup_pkt(su, 0x80, 6, 0x0200, 0, 255);
    control(su, BUF, 255, 1);
    int total = g16(BUF + 2), at = 0, ends = 0;
    for (; at < total; at += ram[BUF + at]) assert(ram[BUF + at]), ends += ram[BUF + at + 1] == 5;
    assert(at == total && total == 49 && ends == 2);
    setup_pkt(su, 0x80, 6, 0x0302, 0x409, 255);
    control(su, BUF, 255, 1);
    assert(ram[BUF] == 22 && ram[BUF + 1] == 3 && ram[BUF + 2] == 'C');
    xhci_pad(0, 1, &s);
    assert(!xhci_pad_ready(0));
    setup_pkt(su, 0, 9, 1, 0, 0);
    control(su, BUF, 0, 0);
    build_ctx(1 | 1 << 2 | 1 << 3); put_slot_ctx_at(3, 5, 1); put_ep_ctx(3, 7, 32, EPRING | 1); put_ep_ctx(2, 3, 32, INTBUF + 0x1000 | 1);
    cmd(12, 1, INCTX, 1);
    assert(xhci_pad_ready(0));
    static const u8 want[20] = {0, 20, 1, 0x10, 7, 255, 0, 0x80, 0xff, 0x7f, 0x23, 1, 0xfe, 0xff};
    post_int(32); // a report is shorter than the buffer
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && evd[2] >> 24 == 13 && (evd[2] & 0xffffff) == 12 && (evd[3] >> 16 & 31) == 3);
    assert(!memcmp(ram + INTBUF, want, 20) && ram[INTBUF + 20] == 0xee);
    drain_all();
    post_int(32); // nothing new: it waits
    xhci_poll();
    assert(!drain_one());
    s.buttons = 0, xhci_pad(0, 1, &s);  // two presses between polls both arrive, motion is merged
    s.buttons = PAD_B, xhci_pad(0, 1, &s);
    s.lx = 5, xhci_pad(0, 1, &s);
    s.lx = 6, xhci_pad(0, 1, &s);
    xhci_poll();
    assert(drain_one() && !g16(INTBUF + 2) && g16(INTBUF + 6) == 0x8000);
    drain_all();
    post_int(32);
    xhci_poll();
    assert(drain_one() && g16(INTBUF + 2) == PAD_B && g16(INTBUF + 6) == 6);
    drain_all();
    trb(INTBUF + 0x1000, BUF, 8, 1 << 10 | 32); // vibration is accepted
    wr(DB0 + 4, 2);
    xhci_poll();
    assert(drain_one() && ev_type() == 32 && evd[2] >> 24 == 1);
    drain_all();
    // Suspended and resumed: unplugged, then back. A snapshot without the record has four ports.
    char path[] = "/tmp/check_xhci_pads.XXXXXX";
    assert(mkstemp(path) >= 0);
    Snap *sn = snap_create(path);
    xhci_save(sn);
    assert(!snap_close(sn) && (sn = snap_open(path)));
    assert(xhci_snap_ok(sn) && xhci_load(sn));
    assert(rd(CAP + 4) >> 24 == 8 && !(rd(PORT5) & 1) && rd(PORT5) & 1 << 17);
    xhci_poll();
    assert(!(rd(PORT5) & 1));
    wr(PORT5, 1 << 17);
    xhci_poll();
    assert(rd(PORT5) == connected);
    // Gone for good, while a read waits
    xhci_pad(0, 0, NULL);
    xhci_poll();
    assert(!(rd(PORT5) & 1) && !xhci_pad_ready(0));
    setenv("SF_PADS", "0", 1);
    xhci_reset(&c);
    snap_close(sn);
    Snap *old = snap_create(path);
    xhci_save(old);
    assert(!snap_close(old) && (old = snap_open(path)));
    unsetenv("SF_PADS");
    xhci_reset(&c);
    assert(rd(CAP + 4) >> 24 == 8 && xhci_load(old) && rd(CAP + 4) >> 24 == 4 && !rd(0x220) && rd(0x210) == 0x03000002);
    xhci_pad(0, 1, NULL);
    xhci_poll();
    assert(!rd(PORT5));
    snap_close(old), unlink(path);
    puts("xhci pads ok");
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "pads")) {
        test_pads();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "both")) {
        test_both();
        return 0;
    }
    int use_tablet = argc == 2 && !strcmp(argv[1], "tablet");
    setenv("XHCI", "1", 1);
    if (use_tablet) {
        unsetenv("SF_TABLET"); // default on whenever XHCI=1
        plugged = 0;
        host_rp = 1;
    } else {
        setenv("SF_TABLET", "0", 1);
        setenv("SF_PADS", "0", 1);
        plugged = 0x101;
        host_rp = 2;
    }
    xhci_reset(&c);
    assert(rd(CAP) == 0x01000020); // CAPLENGTH 0x20, HCIVERSION 1.00
    assert(rd(CAP + 4) == (use_tablet ? 0x08000110 : 0x04000110) && rd(CAP + 8) == 64);
    assert(rd(CAP + 0x10) == 0x800001 && rd(0x200) == 0x02000402 && rd(0x208) == 0x201);
    assert(rd(0x210) == (use_tablet ? 0x03000402 : 0x03000002) && rd(0x218) == 0x203);
    assert(rd(0x220) == (use_tablet ? 0x02000002 : 0) && rd(0x228) == (use_tablet ? 0x405 : 0));
    assert(rd(CAP + 0x14) == DB0 && rd(CAP + 0x18) == RTS);
    assert(rd(PAGE) == 1 && (rd(STS) & 1));
    u32 connected = (1 << 17) | (1 << 10) | (1 << 9) | (7 << 5) | 1;
    u32 dev_port = use_tablet ? PORT0 : PORT1;
    assert(rd(dev_port) == connected);
    for (int k = 0; k < 4; k++) if (k != host_rp - 1) assert(!(rd(PORT0 + k * 16) & 1));
    wr(CMD, 2);
    assert(!rd(CMD) && (rd(STS) & 1) && rd(dev_port) == connected);

    memset(ram + ERST, 0, 16), memset(ram + EVSEG, 0, NEV * 16), memset(ram + CMDRING, 0, NCMD * 16);
    memset(ram + DCBA, 0, 0x100), memset(ram + OUTCTX, 0, 0x400), memset(ram + EP0RING, 0, NEP * 16);
    memset(ram + EPRING, 0, NEP * 16), memset(ram + INCTX, 0, 0x200), memset(ram + BUF, 0, 0x400);
    p64(ERST, EVSEG);
    p32(ERST + 8, NEV / 2);
    p64(ERST + 16, EVSEG + 16 * (NEV / 2));
    p32(ERST + 24, NEV / 2);
    post_link(CMDRING, NCMD, 1);
    wr(ERSTSZ, 2);
    wr64(ERSTBA, ERST);
    wr64(ERDP, EVSEG);
    wr(IMOD, 0x12345678);
    assert(rd(IMOD) == 0x12345678);
    wr(IMAN, 2u);
    assert(rd(IMAN) == 2);
    wr(CONFIG, 16), wr64(DCBAAP, DCBA), wr64(CRCR, CMDRING | 1), wr(DN, 3);
    assert(rd(CONFIG) == 16 && rd64(DCBAAP) == DCBA && rd64(CRCR) == (CMDRING | 1) && rd(DN) == 3);
    wr(PAGE, 0xff);
    assert(rd(PAGE) == 1);

    memset(ram + CMDRING, 0, 16);
    p32(CMDRING + 12, 23 << 10 | 1); // a doorbell while halted does nothing
    wr(DB0, 0);
    assert(!line && !g32(EVSEG));
    memset(ram + CMDRING, 0, 16); // the poll below must not consume that halted-doorbell TRB
    wr(CMD, 1 | 4); // run, interrupts on
    assert(!(rd(STS) & 1) && (rd(CMD) & 5) == 5);

    xhci_poll(); // the connect change for the active port
    expect_port_event_on(host_rp);

    wr(dev_port, 1 << 17 | 1 << 9 | 1 << 4); // clear the connect change, power, reset
    u32 ps = rd(dev_port);
    assert(ps & 2 && !(ps & 1 << 4) && ((ps >> 10) & 15) == 1); // enabled, reset done, full speed
    assert((ps & 1 << 21) && !(ps & 1 << 17));                  // reset change, connect acknowledged
    expect_port_event_on(host_rp);
    wr(dev_port, 1 << 21); // clear those changes
    assert(!(rd(dev_port) & (1 << 21)) && (rd(dev_port) & 2));

    assert(cmd(23, 0, 0, 1) == 0); // No Op
    assert(cmd(9, 0, 0, 1) == 1); // Enable Slot
    assert(cmd(9, 0, 0, 1) == 2);
    assert(cmd(10, 1, 0, 1) == 1); // Disable Slot 1
    assert(cmd(9, 0, 0, 1) == 1); // the freed slot is handed out again

    p64(DCBA + 8, OUTCTX);
    build_ctx(3); // slot + EP0
    put_slot_ctx(1);
    put_ep_ctx(1, 4, 64, EP0RING | 1);
    cmd_extra = 1 << 9; // BSR, then Address Device
    assert(cmd(11, 1, INCTX, 1) == 1 && g32(OUTCTX + 12) == 1 << 27);
    assert(cmd(11, 1, INCTX, 1) == 1); // Address Device
    assert(((g32(OUTCTX + 12) >> 27) & 15) == 2); // addressed in the output slot context
    assert((g32(OUTCTX + 32) & 7) == 1 && g64(OUTCTX + 32 + 8) == (EP0RING | 1));

    build_ctx(3);
    put_slot_ctx(1);
    put_ep_ctx(1, 4, 64, g64(OUTCTX + 32 + 8));
    assert(cmd(13, 1, INCTX, 1) == 1); // Evaluate Context keeps the addressed state
    assert(((g32(OUTCTX + 12) >> 27) & 15) == 2);

    u8 su[8];
    memset(ram + BUF, 0, 0x200);
    setup_pkt(su, 0x80, 6, 0x0100, 0, 8); // GET_DESCRIPTOR device, first 8 bytes
    control(su, BUF, 8, 1);
    assert(nxev == 2);
    xev_check(0, ep_at[1], 1, 1, 0), xev_check(1, ep_at[2], 1, 1, 0);
    assert(ram[BUF] == 18 && ram[BUF + 1] == 1 && ram[BUF + 7] == 64); // only 8 bytes were asked for

    setup_pkt(su, 0x80, 6, 0x0100, 0, 18); // the full device descriptor
    control(su, BUF, 18, 1);
    assert(nxev == 2);
    xev_check(0, ep_at[1], 1, 1, 0), xev_check(1, ep_at[2], 1, 1, 0);
    if (use_tablet) { assert(g16(BUF + 10) == 2); test_tablet(); return 0; }
    assert(g16(BUF + 8) == 0x5346 && g16(BUF + 10) == 1);
    assert(ram[BUF + 14] == 1 && ram[BUF + 15] == 2 && ram[BUF + 16] == 3 && ram[BUF + 17] == 1);

    setup_pkt(su, 0x80, 6, 0x0200, 0, 9); // configuration, header first
    control(su, BUF, 9, 1);
    xev_check(0, ep_at[1], 1, 1, 0), xev_check(1, ep_at[2], 1, 1, 0);
    assert(g16(BUF + 2) == 57);

    memset(ram + BUF, 0, 0x200);
    setup_pkt(su, 0x80, 6, 0x0200, 0, 255); // asking for more than there is: a short packet
    control(su, BUF, 255, 1);
    xev_check(0, ep_at[1], 1, 13, 255 - 57), xev_check(1, ep_at[2], 1, 1, 0);
    assert(g16(BUF + 2) == 57 && ram[BUF + 14] == 3 && ram[BUF + 15] == 1 && ram[BUF + 16] == 2); // interface: HID mouse
    assert(ram[BUF + 19] == 0x21 && g16(BUF + 25) == 58);                   // the HID descriptor
    assert(ram[BUF + 28] == 5 && ram[BUF + 29] == 0x81 && ram[BUF + 30] == 3 && g16(BUF + 31) == 6 && ram[BUF + 33] == 1);

    setup_pkt(su, 0x80, 6, 0x0300, 0, 4); // string 0: en-US
    control(su, BUF, 4, 1);
    assert(ram[BUF] == 4 && ram[BUF + 1] == 3 && ram[BUF + 2] == 9 && ram[BUF + 3] == 4);
    setup_pkt(su, 0x80, 6, 0x0301, 0x0409, 20);
    control(su, BUF, 20, 1);
    assert(ram[BUF] == 20 && ram[BUF + 1] == 3 && ram[BUF + 2] == 'S' && ram[BUF + 4] == 'u');
    setup_pkt(su, 0x80, 6, 0x0302, 0x0409, 42);
    control(su, BUF, 42, 1);
    assert(ram[BUF] == 42 && ram[BUF + 2] == 'S' && ram[BUF + 2 + 28] == 'T'); // "Superfast HID Tablet"
    setup_pkt(su, 0x80, 6, 0x0303, 0x0409, 10);
    control(su, BUF, 10, 1);
    assert(ram[BUF] == 10 && ram[BUF + 2] == '0' && ram[BUF + 4] == '0');

    setup_pkt(su, 0x81, 6, 0x2100, 0, 9); // HID descriptor
    control(su, BUF, 9, 1);
    assert(ram[BUF] == 9 && ram[BUF + 1] == 0x21 && ram[BUF + 6] == 0x22 && g16(BUF + 7) == 58);

    setup_pkt(su, 0x81, 6, 0x2200, 0, 58); // HID report descriptor
    control(su, BUF, 58, 1);
    xev_check(0, ep_at[1], 1, 1, 0), xev_check(1, ep_at[2], 1, 1, 0);
    assert(ram[BUF] == 5 && ram[BUF + 1] == 1 && ram[BUF + 2] == 9 && ram[BUF + 3] == 2); // generic desktop mouse
    assert(ram[BUF + 30] == 9 && ram[BUF + 31] == 0x30 && ram[BUF + 32] == 9 && ram[BUF + 33] == 0x31); // X and Y
    assert(ram[BUF + 36] == 0x26 && ram[BUF + 37] == 0xff && ram[BUF + 38] == 0x7f); // logical max 32767
    assert(ram[BUF + 45] == 9 && ram[BUF + 46] == 0x38 && ram[BUF + 57] == 0xc0);    // wheel, end collection

    setup_pkt(su, 0x00, 5, 7, 0, 0); // SET_ADDRESS
    control(su, BUF, 0, 0);
    assert(nxev == 1);
    xev_check(0, ep_at[2], 1, 1, 0);

    setup_pkt(su, 0x80, 8, 0, 0, 1); // GET_CONFIGURATION before configuring
    control(su, BUF, 1, 1);
    assert(ram[BUF] == 0);

    setup_pkt(su, 0x00, 9, 1, 0, 0); // SET_CONFIGURATION 1
    control(su, BUF, 0, 0);
    assert(nxev == 1);
    xev_check(0, ep_at[2], 1, 1, 0);

    setup_pkt(su, 0x80, 8, 0, 0, 1);
    control(su, BUF, 1, 1);
    assert(ram[BUF] == 1);

    build_ctx(1 | 1 << 3); // slot + EP1 IN
    put_slot_ctx(3);
    put_ep_ctx(3, 7, 6, EPRING | 1);
    assert(cmd(12, 1, INCTX, 1) == 1); // Configure Endpoint
    assert(((g32(OUTCTX + 12) >> 27) & 15) == 3); // configured
    assert((g32(OUTCTX + 3 * 32) & 7) == 1 && g64(OUTCTX + 3 * 32 + 8) == (EPRING | 1));

    setup_pkt(su, 0x21, 10, 125 << 8, 0, 0); // SET_IDLE: 125 x 4 ms
    control(su, BUF, 0, 0);
    assert(nxev == 1);
    xev_check(0, ep_at[2], 1, 1, 0);
    setup_pkt(su, 0xa1, 2, 0, 0, 1); // GET_IDLE
    control(su, BUF, 1, 1);
    assert(ram[BUF] == 125);
    setup_pkt(su, 0x21, 11, 1, 0, 0); // SET_PROTOCOL: report protocol
    control(su, BUF, 0, 0);
    setup_pkt(su, 0xa1, 3, 0, 0, 1); // GET_PROTOCOL
    control(su, BUF, 1, 1);
    assert(ram[BUF] == 1);

    setup_pkt(su, 0xa1, 1, 0x0100, 0, 6); // GET_REPORT of the input report: still zeroed
    control(su, BUF, 6, 1);
    assert(nxev == 2 && !(g32(BUF) | g16(BUF + 4)));

    memset(ram + BUF, 0xaa, 6);
    setup_pkt(su, 0x21, 9, 0x0200, 0, 6); // SET_REPORT with data, discarded
    control(su, BUF, 6, 1);
    assert(nxev == 2);
    xev_check(0, ep_at[1], 1, 1, 0), xev_check(1, ep_at[2], 1, 1, 0);

    setup_pkt(su, 0x80, 6, 0x0f00, 0, 9); // a BOS descriptor: not there, so a stall
    control(su, BUF, 9, 1);
    assert(nxev == 1);
    xev_check(0, ep_at[1], 1, 6, 9);
    assert((g32(OUTCTX + 32) & 7) == 2);
    cmd_extra = 1 << 16;
    cmd(14, 1, 0, 1);
    assert((g32(OUTCTX + 32) & 7) == 3);

    post_int(6); // no report queued yet: the TRB stays put
    assert(!line && !drain_one());
    tablet(12345, 23456, 5, -3);
    xhci_poll();
    expect_int(1, 0);
    assert(ram[INTBUF] == 5 && g16(INTBUF + 1) == 12345 && g16(INTBUF + 3) == 23456 && (signed char)ram[INTBUF + 5] == -3);

    post_int(6);
    tablet(32767, 0, 0, 127);
    xhci_poll();
    expect_int(1, 0);
    assert(!ram[INTBUF] && g16(INTBUF + 1) == 32767 && !g16(INTBUF + 3) && (signed char)ram[INTBUF + 5] == 127);

    post_int(6); // values clamp to the report ranges
    tablet(40000, -1, 0xff, 200);
    xhci_poll();
    expect_int(1, 0);
    assert(ram[INTBUF] == 0x1f && g16(INTBUF + 1) == 32767 && !g16(INTBUF + 3) && (signed char)ram[INTBUF + 5] == 127);

    setup_pkt(su, 0xa1, 1, 0x0100, 0, 6); // GET_REPORT now returns that last report
    control(su, BUF, 6, 1);
    assert(ram[BUF] == 0x1f && g16(BUF + 1) == 32767 && (signed char)ram[BUF + 5] == 127);

    post_int(16); // a bigger buffer than the report: a short packet
    tablet(100, 200, 1, 0);
    xhci_poll();
    expect_int(13, 10);
    assert(ram[INTBUF] == 1 && g16(INTBUF + 1) == 100 && g16(INTBUF + 3) == 200);

    test_halted();
    test_stop_restart();
    test_bulk();
    cmd_extra = 1 << 9; // deconfigure, with no input context to apply
    assert(cmd(12, 1, 0, 1) == 1);
    assert(((g32(OUTCTX + 12) >> 27) & 15) == 2); // back to addressed
    post_int(6); // EP1 IN is gone: a queued report now goes nowhere
    tablet(1, 2, 0, 0);
    xhci_poll();
    assert(!line && !drain_one());

    // Re-enable the endpoint with the queued TRB. Disconnect between
    // submission and poll, and discard the late result without guest DMA.
    build_ctx(1 | 1 << 3);
    put_slot_ctx(3);
    put_ep_ctx(3, 7, 6, int_at | ip_cycle);
    cmd(12, 1, INCTX, 1);
    wr(DB0 + 4, 3);
    assert(waiting);
    tablet(2, 3, 4, 5);
    plugged = 0;
    xhci_poll();
    assert(!done && !waiting && ram[INTBUF] == 0xee && !(rd(PORT1) & 1));
    assert(drain_one() && ev_type() == 32 && evd[2] >> 24 == 4);
    assert(drain_one() && ev_type() == 34 && evd[0] == 2 << 24);
    wr(PORT1, 1 << 17);
    plugged = 0x204;
    xhci_poll();
    assert(drain_one() && ev_type() == 34 && evd[0] == 3 << 24);
    assert((rd(PORT0 + 32) & 3) == 3 && (rd(PORT0 + 32) >> 10 & 15) == 4);
    plugged = 0x301;
    xhci_poll();
    assert(drain_one() && ev_type() == 34 && evd[0] == 2 << 24);
    assert(drain_one() && ev_type() == 34 && evd[0] == 3 << 24);

    wr(PORT1, 1 << 17 | 1 << 4);
    expect_port_event_on(2);
    build_ctx(3);
    put_slot_ctx(1);
    put_ep_ctx(1, 4, 64, EP0RING | 1);
    cmd(11, 1, INCTX, 1);
    cmd(17, 1, 0, 1);
    assert((g32(OUTCTX + 12) >> 27) == 1);

    assert(cmd(11, 2, 0, 5) == 2); // Address Device with no context: TRB error
    assert(cmd(10, 2, 0, 1) == 2); // Disable Slot 2
    assert(cmd(10, 1, 0, 1) == 1); // Disable Slot 1

    post_cmd(23, 0, 0); // a No Op posted, then the HC stops before the doorbell
    assert(!drain_one());
    wr(CMD, 0);
    wr(DB0, 0);
    assert(!line && !drain_one());
    wr(CMD, 1 | 4);
    wr(DB0, 0);
    assert(line && drain_one() && ev_type() == 33 && evd[0] == cmd_at && (int)(evd[2] >> 24) == 1);
    drain_all();

    // Firmware with interrupts disabled polls the ring and advances ERDP
    // without clearing EHB. It must be able to make several trips around.
    wr(CMD, 1);
    for (int i = 0; i < 70; i++) {
        post_cmd(23, 0, 0);
        wr(DB0, 0);
        assert(!line && g32(EVSEG + 16 * ev_idx) == cmd_at);
        ev_idx = (ev_idx + 1) % NEV;
        if (!ev_idx) ev_cycle ^= 1;
        wr64(ERDP, EVSEG + ev_idx * 16);
        assert(!(rd(STS) & 1));
    }
    wr(CMD, 2);
    assert(!rd(CMD) && (rd(STS) & 1) && !rd(CONFIG) && !rd64(DCBAAP) && !rd64(CRCR) && !rd(IMAN) && !rd64(ERDP));
    assert(rd(dev_port) == connected);
    xhci_poll();
    assert(!line && !drain_one());
    assert(nev > 40); // the port, command and transfer events above, through several ring wraps
    puts("xHCI OK");
}
