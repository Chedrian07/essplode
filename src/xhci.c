// SPDX-License-Identifier: GPL-3.0-only
// USB 2 and USB 3 root ports: port 1 is the virtual HID tablet (default on with xHCI),
// port 2 (USB 2.0) or port 3 (USB 3.0) carries one physical passthrough device.
// Ports 5 to 8 (USB 2.0) are the Mac's game controllers, each a virtual wired Xbox 360 controller.
// All guest state and DMA stay under pc_lock.
#include "xhci.h"
#include "usb.h"
#include "pc.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int log_; // XHCI_LOG=1
#define LOG(...) do { if (log_) fprintf(stderr, "xhci: " __VA_ARGS__); } while (0)
static u32 get32(const void *p) { u32 v; memcpy(&v, p, 4); return v; }
static void put32(void *p, u32 v) { memcpy(p, &v, 4); }
static u64 get64(const void *p) { u64 v; memcpy(&v, p, 8); return v; }
static void put64(void *p, u64 v) { memcpy(p, &v, 8); }
enum { CAPLENGTH = 0x20, DBOFF = 0x1000, RTSOFF = 0x2000, CTX = 32 }; // 32-byte contexts (CSZ=0)
enum { OP_CMD = 0x00, OP_STS = 0x04, OP_PAGE = 0x08, OP_DN = 0x10, OP_CRCR = 0x18, OP_DCBAAP = 0x30, OP_CONFIG = 0x38, OP_PORT = 0x400 };
enum { RT_MFINDEX = 0x00, RT_INTR = 0x20, IM_IMAN = 0x00, IM_IMOD = 0x04, IM_ERSTSZ = 0x08, IM_ERSTBA = 0x10, IM_ERDP = 0x18 };
enum { CMD_ENABLE_SLOT = 9, CMD_DISABLE_SLOT = 10, CMD_ADDRESS = 11, CMD_CONFIGURE = 12, CMD_EVALUATE = 13, CMD_RESET_EP = 14, CMD_STOP_EP = 15,
       CMD_SET_TR = 16, CMD_RESET_DEV = 17, CMD_NOOP = 23, TRB_LINK = 6, EV_CMD = 33, EV_XFER = 32, EV_PORT = 34 }; // xHCI 1.2 table 6-91: 34 is Port Status Change (35 is Bandwidth Request)
enum { CC_OK = 1, CC_TRB = 5, CC_STALL = 6, CC_NOSLOT = 9, CC_SHORT = 13 };
enum { P_CCS = 1, P_PED = 2, P_PR = 1 << 4, P_PLS = 0x1e0, P_PP = 1 << 9, P_SPEED = 0xf << 10, P_PIC = 3 << 14, P_WAKE = 7 << 25,
       P_CSC = 1 << 17, P_PEC = 1 << 18, P_PRC = 1 << 21, P_CHG = 0xfe0000 };
enum { PORT_TABLET = 0, PORT_HOST2 = 1, PORT_HOST3 = 2, PORT_PAD = 4 };
enum { DEV_NONE = 0, DEV_TABLET = 1, DEV_HOST = 2, DEV_PAD = 3 }; // DEV_PAD + i: game controller i
static int usb3_port(int p) { return p == 2 || p == 3; }
static u32 status;
static u64 tablet_conn, host_conn;
static int tablet_slot, host_slot, outstanding;
static int pads, pad_conn[XHCI_PADS], pad_slot[XHCI_PADS]; // pads: ports 5 to 8 exist
static int nports(void) { return pads ? XHCI_PORTS : 4; }
static int legacy_mode; // set after loading a legacy "xhci" snapshot: tablet stays off and USB 2.0 host uses port 1
static int host_port(u64 id) { return (id & 255) >= 4 ? PORT_HOST3 : legacy_mode ? PORT_TABLET : PORT_HOST2; }
static u32 connected_port(int p, u64 id) {
    return P_PP | P_CCS | P_CSC | ((u32)(id & 255) << 10) | (usb3_port(p) ? P_PED : 7u << 5);
}
static int pad_kind(int kind) { return kind >= DEV_PAD && kind < DEV_PAD + XHCI_PADS; }
static int *slot_ptr_for_kind(int kind) {
    return kind == DEV_TABLET ? &tablet_slot : kind == DEV_HOST ? &host_slot : pad_kind(kind) ? &pad_slot[kind - DEV_PAD] : NULL;
}
static int slot_for_kind(int kind) { int *p = slot_ptr_for_kind(kind); return p ? *p : 0; }
static CPU *cpu;
static u32 usb_cmd, dnctrl, config, portsc[XHCI_PORTS], portpmsc[XHCI_PORTS], porthlpr[XHCI_PORTS];
static u64 cmd_base, cmd_ptr, dcbaap;
static int cmd_cycle, running, conn_posted;
static u32 iman_ip, iman_ie, imod, erstsz, ehb;
static u64 erstba, erdp;
static u32 ev_seg, ev_off;
static int ev_cycle, ev_pending;

enum { MAX_PARTS = 128, MAX_BYTES = 1 << 20 };
typedef struct { u64 at, addr; u32 len, flags; } Part;
typedef struct {
    u64 ptr;
    int cycle, on, stopped, type;
    UsbRequest *pending;
    Part *parts;
    int count;
} Xep;
typedef struct { int used, state, detached, kind, port; Xep ep[32]; } Xslot;
static Xslot slots[XHCI_SLOTS + 1];

// The virtual HID tablet occupies root port 1 when enabled (default on whenever
// xHCI is present; SF_TABLET=0 disables it). Only the report queue crosses from
// the window/control threads to the controller thread.
#include <pthread.h>
static int tablet;
static int tablet_active;
static const u8 hid_report[] = {
    0x05,1, 0x09,2, 0xa1,1, 0x09,1, 0xa1,0, // Mouse / Pointer
    0x05,9, 0x19,1, 0x29,3, 0x15,0, 0x25,1, 0x75,1, 0x95,3, 0x81,2,
    0x75,5, 0x95,1, 0x81,3, // pad to byte
    0x05,1, 0x09,0x30, 0x09,0x31, 0x15,0, 0x26,255,127, 0x75,16, 0x95,2, 0x81,2,
    0x09,0x38, 0x15,0x81, 0x25,127, 0x75,8, 0x95,1, 0x81,6, 0xc0,0xc0
};
static const u8 hid_device[] = {18,1,0,2,0,0,0,64,0x46,0x53,2,0,0,1,0,0,0,1};
static const u8 hid_config[] = {
    9,2,34,0,1,1,0,0x80,50, 9,4,0,0,1,3,0,0,0,
    9,0x21,0x11,1,0,1,0x22,sizeof hid_report,0, 7,5,0x81,3,6,0,8
};
static pthread_mutex_t hid_mu = PTHREAD_MUTEX_INITIALIZER;
static u8 reports[64][6], current[6], configured, idle;
static unsigned head, tail;

static int axis(int p, int size) {
    if (p <= 0 || size <= 1) return 0;
    if (p >= size - 1) return 32767;
    return ((u64)p * 32767 + (size - 1) / 2) / (size - 1);
}
void xhci_pointer(int x, int y, int w, int h, int buttons, int wheel) {
    pthread_mutex_lock(&hid_mu);
    if (w && h) {
        int a = axis(x, w), b = axis(y, h);
        current[1] = a, current[2] = a >> 8;
        current[3] = b, current[4] = b >> 8;
    }
    if (buttons >= 0) current[0] = buttons & 7;
    // Coalesce motion, preserving button edges and wheel events.
    u8 *last = reports[(tail - 1) % 64];
    if (head != tail && !wheel && !last[5] && last[0] == current[0])
        tail--;
    if (tail - head == 64) head++;
    u8 *dst = reports[tail++ % 64];
    memcpy(dst, current, 6);
    dst[5] = wheel < -127 ? -127 : wheel > 127 ? 127 : wheel;
    pthread_mutex_unlock(&hid_mu);
}
static void update_tablet_active(void) {
    int on = 0;
    if (tablet && running && tablet_conn && tablet_slot >= 1 && tablet_slot <= XHCI_SLOTS) {
        Xslot *s = &slots[tablet_slot];
        int cfg;
        pthread_mutex_lock(&hid_mu);
        cfg = configured;
        pthread_mutex_unlock(&hid_mu);
        on = s->used && !s->detached && s->kind == DEV_TABLET && s->state == 3 && cfg && s->ep[3].on && !s->ep[3].stopped;
    }
    __atomic_store_n(&tablet_active, on, __ATOMIC_RELEASE);
}
int xhci_tablet_active(void) {
    return __atomic_load_n(&tablet_active, __ATOMIC_ACQUIRE);
}
static void hid_reset(void) {
    pthread_mutex_lock(&hid_mu);
    head = tail = configured = idle = 0;
    memset(current, 0, sizeof current);
    __atomic_store_n(&tablet_active, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&hid_mu);
}
static int hid_transfer(UsbRequest *r) {
    u8 *s = r->setup, buf[6] = {0};
    const u8 *data = buf;
    unsigned n = 0;
    r->code = CC_OK;
    if (r->address) {
        if (r->address != 0x81 || !r->interrupt || !configured || r->length < 6)
            goto stall;
        pthread_mutex_lock(&hid_mu);
        if (head == tail) {
            pthread_mutex_unlock(&hid_mu);
            return 0; // NAK, keep the interrupt TD pending
        }
        memcpy(buf, reports[head++ % 64], 6);
        pthread_mutex_unlock(&hid_mu);
        n = 6;
    } else switch (s[0] << 8 | s[1]) {
    case 0x8006: case 0x8106:
        switch (s[3]) {
        case 1: data = hid_device, n = sizeof hid_device; break;
        case 2: data = hid_config, n = sizeof hid_config; break;
        case 0x21: data = hid_config + 18, n = 9; break;
        case 0x22: data = hid_report, n = sizeof hid_report; break;
        default: goto stall;
        }
        break;
    case 0x0009: if (s[2] > 1) goto stall; configured = s[2]; update_tablet_active(); break;
    case 0x8008: buf[0] = configured, n = 1; break;
    case 0x8000: case 0x8100: case 0x8200: n = 2; break;
    case 0x810a: n = 1; break;
    case 0x010b: case 0x0201: break;
    case 0x210a: idle = s[3]; break;
    case 0xa102: buf[0] = idle, n = 1; break;
    case 0xa101:
        pthread_mutex_lock(&hid_mu);
        memcpy(buf, current, 6);
        pthread_mutex_unlock(&hid_mu);
        n = 6;
        break;
    default: goto stall;
    }
    r->actual = n < r->length ? n : r->length;
    memcpy(r->data, data, r->actual);
    return 1;
stall:
    r->code = CC_STALL;
    return 1;
}

// Game controllers. The descriptors and the 20-byte report are those of Microsoft's wired Xbox 360 controller, less its
// headset and security interfaces: Windows (since 8) and Linux have a driver for it and games know it.
enum { PAD_REPORT = 20, PAD_QUEUE = 16 };
static const u8 pad_device[] = {18,1,0,2,0xff,0xff,0xff,8,0x5e,0x04,0x8e,0x02,0x14,0x01,1,2,3,1};
static const u8 pad_config[] = {
    9,2,49,0,1,1,0,0xa0,250, 9,4,0,0,2,0xff,0x5d,1,0,
    17,0x21,0,1,1,0x25,0x81,20,0,0,0,0,0x13,1,8,0,0, 7,5,0x81,3,32,0,4, 7,5,1,3,32,0,8
};
static struct { // under hid_mu
    int present, configured;
    unsigned head, tail;
    u8 now[PAD_REPORT], queue[PAD_QUEUE][PAD_REPORT];
} pad[XHCI_PADS];
static void pad_queue(int i) { // hid_mu held; motion is merged, each change of a button is kept
    u8 *last = pad[i].queue[(pad[i].tail - 1) % PAD_QUEUE];
    unsigned n = pad[i].tail - pad[i].head;
    if (n && !memcmp(last + 2, pad[i].now + 2, 2))
        pad[i].tail--;
    else if (n == PAD_QUEUE)
        pad[i].head++;
    memcpy(pad[i].queue[pad[i].tail++ % PAD_QUEUE], pad[i].now, PAD_REPORT);
}
void xhci_pad(int i, int connected, const XhciPad *s) {
    static const XhciPad none;
    if (i < 0 || i >= XHCI_PADS) return;
    if (!s) s = &none;
    u8 b[PAD_REPORT] = {0, PAD_REPORT, s->buttons, s->buttons >> 8, s->lt, s->rt, s->lx, s->lx >> 8, s->ly, s->ly >> 8,
                        s->rx, s->rx >> 8, s->ry, s->ry >> 8};
    pthread_mutex_lock(&hid_mu);
    pad[i].present = !!connected;
    if (memcmp(pad[i].now, b, PAD_REPORT)) {
        memcpy(pad[i].now, b, PAD_REPORT);
        if (pad[i].configured) pad_queue(i);
    }
    pthread_mutex_unlock(&hid_mu);
}
int xhci_pad_ready(int i) {
    pthread_mutex_lock(&hid_mu);
    int on = i >= 0 && i < XHCI_PADS && pad[i].present && pad[i].configured;
    pthread_mutex_unlock(&hid_mu);
    return on;
}
static int pad_present(int i) {
    pthread_mutex_lock(&hid_mu);
    int on = pads && pad[i].present;
    pthread_mutex_unlock(&hid_mu);
    return on;
}
static void pad_reset(int i) {
    pthread_mutex_lock(&hid_mu);
    pad[i].configured = 0, pad[i].head = pad[i].tail = 0;
    pthread_mutex_unlock(&hid_mu);
}
static int pad_transfer(int i, UsbRequest *r) { // 0: nothing to report yet
    static const char *const names[] = {"", "Superfast", "Controller", "0000001"};
    u8 *s = r->setup, buf[64] = {0};
    const u8 *data = buf;
    unsigned n = 0;
    int done = 1;
    r->code = CC_OK;
    pthread_mutex_lock(&hid_mu);
    if (r->address == 0x81 && pad[i].configured) {
        if (pad[i].head == pad[i].tail) done = 0; // NAK
        else if (r->length < PAD_REPORT) r->code = CC_STALL;
        else memcpy(buf, pad[i].queue[pad[i].head++ % PAD_QUEUE], n = PAD_REPORT);
    } else if (r->address == 1 && pad[i].configured) {
        n = r->length; // the ring of light, and vibration, which we do not have
    } else if (r->address) {
        r->code = CC_STALL;
    } else switch (s[0] << 8 | s[1]) {
    case 0x8006:
        if (s[3] == 1) data = pad_device, n = sizeof pad_device;
        else if (s[3] == 2 && !s[2]) data = pad_config, n = sizeof pad_config;
        else if (s[3] == 3 && s[2] < 4) {
            n = 2;
            if (!s[2]) buf[2] = 9, buf[3] = 4, n = 4;
            else for (const char *t = names[s[2]]; *t; n += 2) buf[n] = *t++;
            buf[0] = n, buf[1] = 3;
        } else r->code = CC_STALL;
        break;
    case 0x0009:
        if (s[2] > 1) { r->code = CC_STALL; break; }
        pad[i].configured = s[2], pad[i].head = pad[i].tail = 0;
        if (s[2]) pad_queue(i); // where it is now
        break;
    case 0x8008: buf[0] = pad[i].configured, n = 1; break;
    case 0x8000: case 0x8100: case 0x8200: n = 2; break;
    case 0x810a: n = 1; break;
    case 0x010b: case 0x0201: break;
    default: r->code = CC_STALL;
    }
    pthread_mutex_unlock(&hid_mu);
    if (!done) return 0;
    if (r->code == CC_OK) {
        r->actual = n < r->length ? n : r->length;
        if (r->in) memcpy(r->data, data, r->actual);
    }
    return 1;
}
int xhci_pad_present(int i) {
    pthread_mutex_lock(&hid_mu);
    int on = pad[i].present;
    pthread_mutex_unlock(&hid_mu);
    return on;
}
void xhci_pad_reset(int i) { pad_reset(i); }
int xhci_pad_transfer(int i, UsbRequest *r) { return pad_transfer(i, r); }
static int virtual_transfer(int kind, UsbRequest *r) { return kind == DEV_TABLET ? hid_transfer(r) : pad_transfer(kind - DEV_PAD, r); }
static void virtual_reset(int kind) {
    if (kind == DEV_TABLET) hid_reset();
    else if (pad_kind(kind)) pad_reset(kind - DEV_PAD);
}

static void cancel_ep(int slot, Xep *e) {
    if (e->pending && slots[slot].kind != DEV_HOST)
        free(e->pending);
    else if (e->pending)
        usb_cancel(e->pending);
    e->pending = NULL;
    free(e->parts);
    e->parts = NULL;
}
// Cancel, leaving the dequeue pointer on the unfinished TD: a doorbell runs it again unless Set TR Dequeue moves it.
static void stop_ep(int slot, Xep *e) {
    if (e->pending)
        e->ptr = e->parts[0].at, e->cycle = e->parts[0].flags & 1;
    cancel_ep(slot, e);
}
static void drop_eps(int slot, int first) {
    for (int i = first; i < 32; i++) {
        Xep *e = &slots[slot].ep[i];
        cancel_ep(slot, e);
        *e = (Xep){0};
    }
}

static int ok(u64 a, u64 n) {
    return n && a + n > a && (a + n <= cpu->ramsize || (a >= 1ull << 32 && a - (1ull << 32) + n <= cpu->hi_size));
}
static int rdma(u64 a, void *b, u32 n) {
    if (!ok(a, n))
        return 0;
    memcpy(b, cpu->ram + a, n);
    return 1;
}
static int wrma(u64 a, const void *b, u32 n) {
    if (!ok(a, n))
        return 0;
    // JIT invalidation tracks individual pages.
    while (n) {
        u32 k = 4096 - (a & 4095);
        if (k > n) k = n;
        ram_write(cpu, a, b, k);
        a += k, b = (const u8 *)b + k, n -= k;
    }
    return 1;
}
static void deliver(void) {
    if (ev_pending && running && (usb_cmd & 4) && iman_ie && !ehb)
        ehb = iman_ip = 1;
    xhci_irq(running && (usb_cmd & 4) && iman_ie && iman_ip);
}
static int ev_entry(u32 seg, u64 *base, u32 *size) {
    u8 e[16];
    if (!erstba || !ok(erstba, erstsz * 16ull) || seg >= erstsz || !rdma(erstba + seg * 16ull, e, 16))
        return 0;
    *base = get64(e) & ~15ull, *size = get32(e + 8) & 0xffff;
    return *size && *base && ok(*base, *size * 16ull);
}
static u64 ev_ptr(void) {
    u64 b;
    u32 s;
    return ev_entry(ev_seg, &b, &s) && ev_off < s ? b + ev_off * 16 : ~0ull;
}
static void ev_reset(void) { ev_seg = ev_off = 0, ev_cycle = 1, ev_pending = 0; }
static void update_erdp(int clear_busy) {
    if (!clear_busy) {
        // Polled firmware can advance ERDP without ever receiving an IRQ.
        if (erdp == ev_ptr()) ev_pending = 0;
        return;
    }
    ehb = 0;
    if (erdp == ev_ptr())
        ev_pending = iman_ip = 0, deliver();
    else if (ev_pending)
        xhci_irq(0), deliver(); // still events past ERDP: raise the line again
    else
        deliver();
}
static void post_event(u32 d0, u32 d1, u32 d2, u32 d3) {
    u64 b;
    u32 s;
    if (!ev_entry(ev_seg, &b, &s) || ev_off >= s) {
        LOG("no event ring segment %u for an event\n", ev_seg);
        return;
    }
    u8 t[16] = {0};
    put32(t, d0), put32(t + 4, d1), put32(t + 8, d2), put32(t + 12, d3 | ev_cycle);
    // Publish the cycle bit last, after payload and any IN DMA.
    u64 dst = b + ev_off * 16ull;
    if (ev_pending && dst == erdp) {
        status |= 1 << 12; // ring overflow: stop instead of overwriting unread events
        running = 0;
        usb_cmd &= ~1u;
        update_tablet_active();
        deliver();
        return;
    }
    wrma(dst, t, 12);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (!wrma(dst + 12, t + 12, 4)) {
        LOG("event ring at %llx unreadable\n", b + ev_off * 16ull);
        return;
    }
    if (++ev_off == s) {
        ev_off = 0;
        if (++ev_seg == erstsz)
            ev_seg = 0, ev_cycle ^= 1;
    }
    status |= 8;
    ev_pending = 1;
    deliver();
}
static void complete(u64 trb, int slot, int code) {
    post_event(trb, trb >> 32, (u32)code << 24, EV_CMD << 10 | (u32)slot << 24);
}
static void post_xfer(int slot, int dci, u64 trb, int code, u32 residual, int ed) {
    post_event(trb, trb >> 32, (u32)code << 24 | residual, EV_XFER << 10 | (u32)slot << 24 | (u32)dci << 16 | (ed ? 4 : 0));
}
static void post_port(int p) {
    status |= 16;
    post_event((u32)(p + 1) << 24, 0, CC_OK << 24, EV_PORT << 10);
}

/* device contexts: 32-byte contexts after the 32-byte input control context, CSZ=0 */
static u64 dcba_slot(int slot) {
    u8 b[8];
    if (slot < 1 || slot > XHCI_SLOTS || !dcbaap || !ok(dcbaap, (slot + 1) * 8) || !rdma(dcbaap + slot * 8ull, b, 8))
        return 0;
    u64 out = get64(b);
    return !(out & 63) && ok(out, 32 * CTX) ? out : 0;
}
static void patch_slot(int slot, u64 out, int state) {
    u32 v = (u32)state << 27 | (state >= 2 ? (u32)slot : 0);
    if (out)
        wrma(out + 12, &v, 4);
}
static void sync_ep(int slot, int dci) { // the output endpoint context follows our dequeue
    u64 out = dcba_slot(slot);
    Xep *e = &slots[slot].ep[dci];
    if (!out || !e->on)
        return;
    u8 b[8];
    if (rdma(out + dci * CTX, b, 4))
        put32(b, (get32(b) & ~7u) | (e->stopped ? e->stopped : 1)), wrma(out + dci * CTX, b, 4);
    put64(b, e->ptr | (u64)e->cycle);
    wrma(out + dci * CTX + 8, b, 8);
}
static int apply_ctx(int slot, u64 in, int mode, int newstate) { // mode 0 address, 1 configure, 2 evaluate
    u64 out = dcba_slot(slot);
    if (!out || !in || slot < 1 || slot > XHCI_SLOTS || !slots[slot].used)
        return 0;
    u8 icc[32], ctx[32][CTX];
    if ((in & 63) || !ok(in, 33 * CTX) || !rdma(in, icc, 32))
        return 0;
    u32 drop = get32(icc), add = get32(icc + 4);
    Xslot *s = &slots[slot];
    int kind = s->kind, port = s->port;
    if (!mode && add != 3)
        return 0;
    if (mode && (kind == DEV_NONE || slot != slot_for_kind(kind) || (drop & 3)))
        return 0;
    for (int i = 0; i < 32; i++) {
        if (!(add >> i & 1))
            continue;
        u8 *c = ctx[i];
        if (!rdma(in + (i + 1) * CTX, c, CTX))
            return 0;
        if (!i) {
            if (!mode) {
                int rp = (get32(c + 4) >> 16) & 255;
                if (rp == PORT_TABLET + 1 && tablet_conn)
                    kind = DEV_TABLET, port = PORT_TABLET;
                else if (host_conn && rp == host_port(host_conn) + 1)
                    kind = DEV_HOST, port = host_port(host_conn);
                else if (rp > PORT_PAD && rp <= PORT_PAD + XHCI_PADS && pad_conn[rp - PORT_PAD - 1])
                    kind = DEV_PAD + rp - PORT_PAD - 1, port = rp - 1;
                else
                    return 0;
                if (!(portsc[port] & P_PED))
                    return 0;
                int cur = slot_for_kind(kind);
                if ((cur && cur != slot) || (s->kind && s->kind != kind))
                    return 0;
            }
        } else if (mode != 2) {
            int type = get32(c + 4) >> 3 & 7;
            if (i == 1 ? type != 4 : (type != 2 + (i & 1) * 4 && type != 3 + (i & 1) * 4))
                return 0;
            if ((get32(c) >> 10 & 31) || !(get64(c + 8) & ~15ull))
                return 0; // no streams
        }
    }
    if (!mode) {
        drop_eps(slot, 1);
        s->kind = kind;
        s->port = port;
        *slot_ptr_for_kind(kind) = slot;
    }
    for (int i = 0; i < 32; i++) {
        Xep *e = &s->ep[i];
        u64 addr = out + i * CTX;
        u8 *c = ctx[i];
        if (add >> i & 1) {
            if (mode == 2) { // evaluate only writable fields, preserving dequeue and endpoint state
                if (i == 1)
                    wrma(addr + 6, c + 6, 2);
                else if (!i) {
                    wrma(addr + 4, c + 4, 2);
                    wrma(addr + 8, c + 8, 4);
                }
                continue;
            }
            wrma(addr, c, CTX);
            if (i) {
                cancel_ep(slot, e);
                u64 deq = get64(c + 8);
                *e = (Xep){.ptr = deq & ~15ull, .cycle = deq & 1, .on = 1, .type = get32(c + 4) >> 3 & 7};
                sync_ep(slot, i);
            }
        } else if (i && (drop >> i & 1)) {
            cancel_ep(slot, e);
            *e = (Xep){0};
            wrma(addr, (u8[CTX]){0}, CTX);
        }
    }
    s->state = newstate;
    patch_slot(slot, out, newstate);
    update_tablet_active();
    return 1;
}
// Snapshot a complete transfer before submitting it. In particular, a cycle
// mismatch in the middle of a control transfer must leave Setup unconsumed.
enum { NORMAL = 1, SETUP, DATA, TR_STATUS, ISOCH, LINK, EVENT_DATA, NOOP,
       ISP = 4, CHAIN = 16, IOC = 32, IDT = 64 };
static void run_ep(int slot, int dci) {
    if (slot < 1 || slot > XHCI_SLOTS)
        return;
    Xslot *s = &slots[slot];
    Xep *e = &s->ep[dci];
    int is_virtual = s->kind != DEV_HOST;
    if (s->kind == DEV_NONE || slot != slot_for_kind(s->kind) || !e->on || e->pending || e->stopped || !running)
        return;
    Part parts[MAX_PARTS];
    u64 at = e->ptr;
    int cycle = e->cycle, count = 0, control = dci == 1, status_seen = 0, data_seen = 0;
    int in = dci & 1;
    u32 length = 0;
    for (int guard = 0; guard < MAX_PARTS * 2; guard++) {
        u8 t[16];
        if (!rdma(at, t, 16))
            break;
        u32 f = get32(t + 12), type = f >> 10 & 63, n = get32(t + 8) & 0x1ffff;
        u64 arg = get64(t);
        if ((f & 1) != cycle)
            return;
        if (type == LINK) {
            at = arg & ~15ull;
            cycle ^= (f >> 1) & 1;
            continue;
        }
        if (!count && type == NOOP) {
            e->ptr = at + 16, e->cycle = cycle;
            sync_ep(slot, dci);
            if (f & IOC) post_xfer(slot, dci, at, CC_OK, 0, 0);
            at += 16;
            continue;
        }
        if (count == MAX_PARTS)
            break;
        Part *p = &parts[count];
        *p = (Part){at, arg, 0, f};
        if (control && !count) {
            if (type != SETUP || !(f & IDT) || n != 8)
                break;
            in = (arg >> 7) & 1;
        } else if (type == EVENT_DATA && count) {
            // Event Data may terminate either the Data or Status stage.
        } else if (control && type == TR_STATUS && !status_seen) {
            if (length != parts[0].addr >> 48)
                break;
            status_seen = 1;
        } else {
            if (status_seen || type != (control && !data_seen ? DATA : NORMAL) ||
                (type == DATA && ((f >> 16) & 1) != in) || n > 65536 || length + n > MAX_BYTES)
                break;
            if (f & IDT ? in || n > 8 : n && !ok(arg, n))
                break;
            data_seen = 1;
            p->len = n;
            length += n;
        }
        count++;
        at += 16;
        if ((control && !status_seen) || (f & CHAIN))
            continue;

        // Include cancelled host requests awaiting a worker acknowledgement.
        if (!is_virtual && outstanding >= 64) break;
        UsbRequest *r = calloc(1, sizeof *r + length);
        e->parts = malloc(count * sizeof *p);
        if (!r || !e->parts) {
            free(r);
            free(e->parts);
            e->parts = NULL;
            break;
        }
        memcpy(e->parts, parts, count * sizeof *p);
        e->count = count;
        r->connection = is_virtual ? 0 : host_conn;
        r->length = length;
        r->in = in;
        r->interrupt = (e->type & 3) == 3;
        if (control)
            put64(r->setup, parts[0].addr);
        else
            r->address = (dci >> 1) | (in << 7);
        if (!in) {
            u32 off = 0;
            for (int i = 0; i < count; i++) {
                Part *q = &parts[i];
                if (q->flags & IDT)
                    memcpy(r->data + off, &q->addr, q->len);
                else if (q->len)
                    rdma(q->addr, r->data + off, q->len);
                off += q->len;
            }
        }
        e->pending = r;
        e->ptr = at, e->cycle = cycle;
        if (is_virtual) {
            pthread_mutex_lock(&hid_mu);
            int ready = s->kind != DEV_TABLET ? r->address != 0x81 || !pad[s->kind - DEV_PAD].configured || pad[s->kind - DEV_PAD].head != pad[s->kind - DEV_PAD].tail : dci == 1 || !configured || r->address != 0x81 || !r->interrupt || r->length < 6 || head != tail;
            pthread_mutex_unlock(&hid_mu);
            if (ready) pc_kick();
            return;
        }
        outstanding++;
        usb_submit(r);
        return;
    }
    e->stopped = 2;
    sync_ep(slot, dci);
    post_xfer(slot, dci, at, CC_TRB, 0, 0);
    update_tablet_active();
}
static void finish(int slot, int dci, UsbRequest *r) {
    Xep *e = &slots[slot].ep[dci];
    u32 off = 0, edtla = 0;
    int short_seen = 0;
    e->pending = NULL;
    if (r->actual > r->length)
        r->code = 3; // babble
    if (r->code != CC_OK) {
        Part *p = &e->parts[dci == 1 ? 1 : 0];
        e->stopped = 2; // halted until Reset Endpoint
        sync_ep(slot, dci);
        post_xfer(slot, dci, p->at, r->code, p->len, 0);
        update_tablet_active();
    } else {
        sync_ep(slot, dci);
        for (int i = 0; i < e->count; i++) {
            Part *p = &e->parts[i];
            int type = p->flags >> 10 & 63;
            if (type == EVENT_DATA) {
                if (p->flags & IOC)
                    post_xfer(slot, dci, p->addr, CC_OK, edtla, 1);
                edtla = 0;
                continue;
            }
            if (type == TR_STATUS)
                short_seen = 0;
            if (short_seen) continue;
            u32 n = p->len < r->actual - off ? p->len : r->actual - off;
            if (r->in && n)
                wrma(p->addr, r->data + off, n);
            off += n;
            edtla += n;
            short_seen = n < p->len;
            if ((p->flags & IOC) || (short_seen && (p->flags & ISP)))
                post_xfer(slot, dci, p->at, short_seen ? CC_SHORT : CC_OK, p->len - n, 0);
        }
    }
    free(e->parts);
    e->parts = NULL;
}
static void run_commands(void) {
    if (!running || !cmd_base)
        return;
    for (int guard = 0; running && guard < 256; guard++) {
        u8 t[16];
        u64 at = cmd_ptr;
        if (!rdma(at, t, 16)) {
            LOG("command ring at %llx unreadable\n", at);
            return;
        }
        u32 dw3 = get32(t + 12);
        if ((dw3 & 1) != (u32)cmd_cycle)
            return;
        u32 type = dw3 >> 10 & 63, slot = dw3 >> 24;
        u64 param = get64(t);
        if (type == TRB_LINK) {
            cmd_ptr = param & ~15ull;
            if (dw3 & 2)
                cmd_cycle ^= 1;
            continue;
        }
        cmd_ptr += 16;
        switch (type) {
        case CMD_NOOP:
            complete(at, 0, CC_OK);
            break;
        case CMD_ENABLE_SLOT: {
            int lim = config > XHCI_SLOTS ? XHCI_SLOTS : config, s = 0;
            for (int k = 1; k <= lim; k++)
                if (!slots[k].used) {
                    s = k;
                    break;
                }
            if (s) {
                memset(&slots[s], 0, sizeof slots[s]);
                slots[s].used = 1, slots[s].state = 1;
            }
            complete(at, s, s ? CC_OK : CC_NOSLOT);
            break;
        }
        case CMD_DISABLE_SLOT:
            if (!slot || slot > XHCI_SLOTS || !slots[slot].used) {
                complete(at, slot, 11); // Slot Not Enabled
                break;
            }
            if ((int)slot == slot_for_kind(slots[slot].kind))
                *slot_ptr_for_kind(slots[slot].kind) = 0;
            drop_eps(slot, 1);
            memset(&slots[slot], 0, sizeof slots[slot]);
            update_tablet_active();
            complete(at, slot, CC_OK);
            break;
        case CMD_ADDRESS:
            if (apply_ctx(slot, param, 0, dw3 & 512 ? 1 : 2)) {
                slots[slot].detached = 0;
                complete(at, slot, CC_OK);
            } else
                complete(at, slot, CC_TRB);
            break;
        case CMD_CONFIGURE: {
            int code = CC_TRB;
            if (slot >= 1 && slot <= XHCI_SLOTS && slots[slot].used) {
                if (dw3 >> 9 & 1) { // deconfigure: drop everything but EP0, back to addressed
                    drop_eps(slot, 2);
                    slots[slot].state = 2;
                    u64 out = dcba_slot(slot);
                    patch_slot(slot, out, 2);
                    if (out)
                        wrma(out + 2 * CTX, (u8[30 * CTX]){0}, 30 * CTX);
                    update_tablet_active();
                    code = CC_OK;
                } else if (apply_ctx(slot, param, 1, 3))
                    code = CC_OK;
            }
            complete(at, slot, code);
            break;
        }
        case CMD_EVALUATE:
            complete(at, slot, slot >= 1 && slot <= XHCI_SLOTS && slots[slot].used && apply_ctx(slot, param, 2, slots[slot].state ? slots[slot].state : 3) ? CC_OK : CC_TRB);
            break;
        case CMD_RESET_EP:
        case CMD_STOP_EP:
        case CMD_SET_TR: {
            int dci = dw3 >> 16 & 31;
            int code = CC_TRB;
            // Restored detached endpoints are already quiescent during unplug teardown.
            if (type == CMD_STOP_EP && slot && slot <= XHCI_SLOTS && slots[slot].detached &&
                (dci == 1 || (dci >= 2 && slots[slot].state == 3)))
                code = CC_OK;
            else if (slot && slot <= XHCI_SLOTS && dci && slots[slot].ep[dci].on) {
                Xep *e = &slots[slot].ep[dci];
                if (type == CMD_STOP_EP && e->pending)
                    post_xfer(slot, dci, e->parts[0].at, 26, e->parts[0].len, 0);
                if (type == CMD_STOP_EP)
                    stop_ep(slot, e);
                else
                    cancel_ep(slot, e);
                if (type == CMD_SET_TR)
                    e->ptr = param & ~15ull, e->cycle = param & 1;
                e->stopped = 3;
                sync_ep(slot, dci);
                update_tablet_active();
                code = CC_OK;
            }
            complete(at, slot, code);
            break;
        }
        case CMD_RESET_DEV:
            if (slot >= 1 && slot <= XHCI_SLOTS && slots[slot].used) {
                Xslot *s = &slots[slot];
                drop_eps(slot, 2);
                cancel_ep(slot, &s->ep[1]);
                virtual_reset(s->kind);
                s->state = 1;
                u64 out = dcba_slot(slot);
                patch_slot(slot, out, 1);
                if (out) wrma(out + 2 * CTX, (u8[30 * CTX]){0}, 30 * CTX);
                update_tablet_active();
                complete(at, slot, CC_OK);
            } else
                complete(at, slot, CC_TRB);
            break;
        case 18: case 19: case 20: case 21: // force event, negotiate bandwidth, latency, port bandwidth: nothing to do
            complete(at, slot, CC_OK);
            break;
        default:
            LOG("command type %u at %llx\n", type, at);
            complete(at, slot, CC_TRB);
            break;
        }
    }
    LOG("command ring did not stop\n");
}
static void hw_reset(void) {
    usb_cmd = dnctrl = config = 0, running = 0, conn_posted = 0;
    cmd_base = cmd_ptr = dcbaap = 0, cmd_cycle = 0;
    memset(portsc, 0, sizeof portsc), memset(portpmsc, 0, sizeof portpmsc), memset(porthlpr, 0, sizeof porthlpr);
    status = 0;
    if (tablet) hid_reset();
    tablet_conn = tablet ? 1 : 0;
    host_conn = usb_connection();
    for (int i = 0; i < XHCI_PADS; i++)
        pad_reset(i), pad_slot[i] = 0, pad_conn[i] = pad_present(i);
    for (int i = 0; i < XHCI_PORTS; i++)
        portsc[i] = P_PP | (5 << 5);
    if (tablet_conn)
        portsc[PORT_TABLET] = connected_port(PORT_TABLET, tablet_conn);
    if (host_conn) {
        int p = host_port(host_conn);
        portsc[p] = connected_port(p, host_conn);
    }
    for (int i = 0; i < XHCI_PADS; i++)
        if (pad_conn[i]) portsc[PORT_PAD + i] = connected_port(PORT_PAD + i, 1); // full speed
    for (int i = 1; i <= XHCI_SLOTS; i++)
        drop_eps(i, 1);
    memset(slots, 0, sizeof slots);
    tablet_slot = host_slot = 0;
    iman_ip = iman_ie = imod = erstsz = ehb = 0, erstba = erdp = 0;
    ev_reset();
    update_tablet_active();
    xhci_irq(0);
}
void xhci_reset(CPU *c) {
    cpu = c, log_ = getenv("XHCI_LOG") != 0;
    for (int i = 1; i <= XHCI_SLOTS; i++)
        drop_eps(i, 1);
    legacy_mode = 0;
    tablet = usb_tablet_enabled();
    pads = usb_pads_enabled();
    hw_reset();
}
static void detach_slot(int *slot_ptr) {
    int s = *slot_ptr;
    if (!s) return;
    for (int i = 1; i < 32; i++) {
        Xep *e = &slots[s].ep[i];
        if (running && e->pending)
            post_xfer(s, i, e->parts[0].at, 4, e->pending->length, 0);
    }
    drop_eps(s, 1);
    slots[s].kind = DEV_NONE;
    slots[s].port = 0;
    *slot_ptr = 0;
}
void xhci_poll(void) {
    if (!cpu)
        return;
    // Virtual tablet on port 1 (keeps disconnect visible after restore until CSC is cleared).
    u64 tnow = tablet ? 1 : 0;
    if (tablet && !tablet_conn && (portsc[PORT_TABLET] & P_CSC)) tnow = 0;
    if (tnow != tablet_conn) {
        detach_slot(&tablet_slot);
        if (tablet_conn) {
            portsc[PORT_TABLET] = P_PP | P_CSC | (5 << 5);
            conn_posted &= ~(1 << PORT_TABLET);
        }
        tablet_conn = tnow;
        if (tnow) {
            portsc[PORT_TABLET] = connected_port(PORT_TABLET, tnow);
            conn_posted &= ~(1 << PORT_TABLET);
        }
        update_tablet_active();
    }
    // Physical passthrough device on port 2 (USB 2.0) or port 3 (USB 3.0).
    u64 hnow = usb_connection();
    if (hnow && hnow != host_conn) { // as below: its port is seen empty first, after a restore or a quick replug
        int p = host_port(hnow);
        if ((host_conn && p == host_port(host_conn)) || (portsc[p] & (P_CSC | P_CCS)) == P_CSC) hnow = 0;
    }
    if (hnow != host_conn) {
        detach_slot(&host_slot);
        if (host_conn) {
            int p = host_port(host_conn);
            portsc[p] = P_PP | P_CSC | (5 << 5);
            conn_posted &= ~(1 << p);
        }
        host_conn = hnow;
        if (hnow) {
            int p = host_port(hnow);
            portsc[p] = connected_port(p, hnow);
            conn_posted &= ~(1 << p);
        }
    }
    for (int i = 0; i < XHCI_PADS; i++) {
        int p = PORT_PAD + i, now = pad_present(i);
        // The guest must see an unplugging before the next device: after a restore, and when one goes and comes between polls.
        if (now && !pad_conn[i] && (portsc[p] & P_CSC)) now = 0;
        if (now == pad_conn[i]) continue;
        detach_slot(&pad_slot[i]);
        pad_reset(i);
        portsc[p] = now ? connected_port(p, 1) : (u32)(P_PP | P_CSC | (5 << 5));
        conn_posted &= ~(1 << p);
        pad_conn[i] = now;
    }
    if (running)
        for (int p = 0; p < nports(); p++)
            if (!(conn_posted & (1 << p)) && erstba && erstsz && (portsc[p] & P_CSC)) {
                conn_posted |= 1 << p;
                post_port(p);
            }
    for (int slot = 1; running && slot <= XHCI_SLOTS; slot++) {
        int kind = slots[slot].kind;
        if (kind == DEV_NONE || kind == DEV_HOST || slot != slot_for_kind(kind)) continue;
        for (int dci = 1; dci < 32; dci++) {
            for (int n = 0; n < 64; n++) {
                UsbRequest *r = slots[slot].ep[dci].pending;
                if (!r || !virtual_transfer(kind, r)) break;
                finish(slot, dci, r);
                free(r);
                run_ep(slot, dci);
            }
        }
    }
    for (int n = 0; n < 128; n++) { // drain completions even while halted, so requests are freed
        UsbRequest *r = usb_take();
        if (!r)
            break;
        if (outstanding > 0)
            outstanding--;
        int dci = r->address ? (r->address & 15) * 2 + (r->address >> 7) : 1;
        if (host_slot) {
            Xep *e = &slots[host_slot].ep[dci];
            if (e->pending == r && running) {
                finish(host_slot, dci, r);
                run_ep(host_slot, dci);
            } else if (e->pending == r) // halted: the result is dropped, but the endpoint must not keep the pointer
                e->pending = NULL, free(e->parts), e->parts = NULL;
        }
        free(r);
    }
    deliver();
}
static u32 cap_read(u32 off) {
    switch (off) {
    case 0x00: return CAPLENGTH | 0x0100u << 16; // CAPLENGTH, HCIVERSION 1.00
    case 0x04: return XHCI_SLOTS | 1 << 8 | (u32)nports() << 24;
    case 0x08: return 4 << 4; // 16 ERST entries
    case 0x10: return 1 | (0x80 << 16); // AC64, extended capabilities at 0x200
    case 0x14: return DBOFF;
    case 0x18: return RTSOFF;
    case 0x200: return 0x02000402; // USB 2.0, next capability four dwords on
    case 0x204: return 0x20425355;
    case 0x208: return 2 << 8 | 1;
    case 0x210: return pads ? 0x03000402 : 0x03000002; // USB 3.0
    case 0x214: return 0x20425355;
    case 0x218: return 2 << 8 | 3;
    case 0x220: return pads ? 0x02000002 : 0; // USB 2.0 again: the game controllers' ports
    case 0x224: return pads ? 0x20425355 : 0;
    case 0x228: return pads ? XHCI_PADS << 8 | (PORT_PAD + 1) : 0;
    }
    return 0;
}
static u32 port_read(u32 r) {
    int p = (r - OP_PORT) / 16, k = (r & 15) / 4;
    return k == 0 ? portsc[p] : k == 1 ? portpmsc[p] : k == 2 ? 0 : porthlpr[p];
}
static void port_write(u32 r, u32 v) {
    int p = (r - OP_PORT) / 16, k = (r & 15) / 4;
    if (k == 0) { // change bits are write-1-to-clear; CCS/PED/speed are the hardware's
        u32 cur = portsc[p] & ~(v & P_CHG);
        cur = (cur & ~(P_PIC | P_WAKE)) | (v & (P_PIC | P_WAKE));
        portsc[p] = cur;
        if ((v & P_CSC) && ((tablet && p == PORT_TABLET && !tablet_conn) || (p >= PORT_PAD ? !pad_conn[p - PORT_PAD] : !host_conn))) pc_kick();
        if ((v & P_PR) || (usb3_port(p) && (v >> 31))) {
            if ((cur & P_CCS)) { // reset completes at once: enabled, U0
                int s = tablet && p == PORT_TABLET ? tablet_slot : p >= PORT_PAD ? pad_slot[p - PORT_PAD] : 0;
                for (int dci = 2; s && dci < 32; dci++) // reads left waiting would stall on the unconfigured device
                    if (slots[s].ep[dci].pending) stop_ep(s, &slots[s].ep[dci]), sync_ep(s, dci);
                if (tablet && p == PORT_TABLET) hid_reset();
                if (p >= PORT_PAD) pad_reset(p - PORT_PAD);
                cur = (cur & ~(P_PLS | P_PR)) | P_PED | P_PRC | (v >> 31 ? 1 << 19 : 0);
                portsc[p] = cur;
                post_port(p);
            } else
                LOG("port %d reset with nothing connected\n", p);
        }
    } else if (k == 1)
        portpmsc[p] = v;
    else if (k == 3)
        porthlpr[p] = v;
}
static u32 read32(u32 off) {
    if (off < CAPLENGTH || (off >= 0x200 && off < 0x230))
        return cap_read(off);
    if (off < DBOFF) {
        u32 r = off - CAPLENGTH;
        if (r >= OP_PORT && r < OP_PORT + (u32)nports() * 16)
            return port_read(r);
        switch (r) {
        case OP_CMD: return usb_cmd;
        case OP_STS: return (running ? 0 : 1) | status;
        case OP_PAGE: return 1; // 4 KiB pages
        case OP_DN: return dnctrl;
        case OP_CRCR: return cmd_base | cmd_cycle;
        case OP_CRCR + 4: return cmd_base >> 32;
        case OP_DCBAAP: return dcbaap;
        case OP_DCBAAP + 4: return dcbaap >> 32;
        case OP_CONFIG: return config;
        }
        return 0;
    }
    if (off < RTSOFF)
        return 0; // doorbells read as zero
    u32 r = off - RTSOFF;
    if (r < RT_INTR)
        return r ? 0 : (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 125000) & 0x3fff;
    r -= RT_INTR;
    if (r >= 0x20)
        return 0; // one interrupter
    switch (r) {
    case IM_IMAN: return iman_ip | iman_ie << 1;
    case IM_IMOD: return imod;
    case IM_ERSTSZ: return erstsz;
    case IM_ERSTBA: return erstba;
    case IM_ERSTBA + 4: return erstba >> 32;
    case IM_ERDP: return erdp | ehb << 3;
    case IM_ERDP + 4: return erdp >> 32;
    }
    return 0;
}
static void write32(u32 off, u32 v) {
    if (off < CAPLENGTH)
        return;
    if (off < DBOFF) {
        u32 r = off - CAPLENGTH;
        if (r >= OP_PORT && r < OP_PORT + (u32)nports() * 16) {
            port_write(r, v);
            return;
        }
        switch (r) {
        case OP_CMD:
            if (v & 2) { // HCRST: self-clearing, everything back to its reset state
                hw_reset();
                return;
            }
            running = !!(v & 1), usb_cmd = v & ~2u;
            update_tablet_active();
            if (running) xhci_poll();
            else deliver();
            return;
        case OP_STS: status &= ~(v & 0x41c); return;
        case OP_DN: dnctrl = v; return;
        case OP_CRCR: cmd_base = (cmd_base & ~0xffffffffull) | (v & ~63u), cmd_cycle = v & 1, cmd_ptr = cmd_base; return;
        case OP_CRCR + 4: cmd_base = (cmd_base & 0xffffffffull) | ((u64)v << 32), cmd_ptr = cmd_base; return;
        case OP_DCBAAP: dcbaap = (dcbaap & ~0xffffffffull) | (v & ~63u); return;
        case OP_DCBAAP + 4: dcbaap = (dcbaap & 0xffffffffull) | ((u64)v << 32); return;
        case OP_CONFIG: config = v & 0xff; return;
        }
        return;
    }
    if (off < RTSOFF) {
        u32 k = (off - DBOFF) / 4;
        if (k == 0)
            run_commands();
        else if (k >= 1 && k <= XHCI_SLOTS) {
            int target = v & 0xff;
            if (running && target > 0 && target < 32) {
                Xep *e = &slots[k].ep[target];
                if (e->stopped == 3) {
                    e->stopped = 0;
                    update_tablet_active();
                }
                run_ep(k, target);
            }
            else
                LOG("doorbell %u = %x (no such endpoint)\n", k, v);
        } else
            LOG("doorbell %u = %x\n", k, v);
        return;
    }
    u32 r = off - RTSOFF;
    if (r < RT_INTR)
        return;
    r -= RT_INTR;
    if (r >= 0x20)
        return;
    switch (r) {
    case IM_IMAN:
        iman_ie = v >> 1 & 1;
        if (v & 1)
            iman_ip = 0;
        deliver();
        return;
    case IM_IMOD: imod = v; return;
    case IM_ERSTSZ: erstsz = v & 31; if (erstsz > 16) erstsz = 16, ev_reset(); return;
    case IM_ERSTBA: erstba = (erstba & ~0xffffffffull) | (v & ~63u); return;
    case IM_ERSTBA + 4: erstba = (erstba & 0xffffffffull) | ((u64)v << 32), ev_reset(); return;
    case IM_ERDP: erdp = (erdp & ~0xffffffffull) | (v & ~15u); update_erdp(v & 8); return;
    case IM_ERDP + 4: erdp = (erdp & 0xffffffffull) | ((u64)v << 32); update_erdp(0); return;
    }
}
static int is64reg(u32 off) {
    return off == CAPLENGTH + OP_CRCR || off == CAPLENGTH + OP_DCBAAP || off == RTSOFF + RT_INTR + IM_ERSTBA || off == RTSOFF + RT_INTR + IM_ERDP;
}
static u64 read64(u32 off) { return read32(off) | (u64)read32(off + 4) << 32; }
static void write64(u32 off, u64 v) {
    if (off == CAPLENGTH + OP_CRCR) {
        cmd_base = v & ~63ull, cmd_cycle = v & 1, cmd_ptr = cmd_base;
    } else if (off == CAPLENGTH + OP_DCBAAP)
        dcbaap = v & ~63ull;
    else if (off == RTSOFF + RT_INTR + IM_ERSTBA)
        erstba = v & ~63ull, ev_reset();
    else if (off == RTSOFF + RT_INTR + IM_ERDP)
        { erdp = v & ~15ull; update_erdp(v & 8); }
    else
        write32(off, v), write32(off + 4, v >> 32);
}
void xhci_mmio(u32 off, void *b, int n, int wr) {
    if (!cpu)
        return;
    while (n > 0) {
        if (!wr) {
            if (n >= 8 && !(off & 7) && is64reg(off)) {
                u64 v = read64(off);
                memcpy(b, &v, 8), b = (u8 *)b + 8, off += 8, n -= 8;
            } else if (n >= 4 && !(off & 3)) {
                u32 v = read32(off);
                memcpy(b, &v, 4), b = (u8 *)b + 4, off += 4, n -= 4;
            } else {
                u8 v = read32(off & ~3u) >> (off & 3) * 8;
                memcpy(b, &v, 1), b = (u8 *)b + 1, off++, n--;
            }
        } else if (n >= 8 && !(off & 7) && is64reg(off)) {
            u64 v;
            memcpy(&v, b, 8), write64(off, v), b = (u8 *)b + 8, off += 8, n -= 8;
        } else if (n >= 4 && !(off & 3)) {
            u32 v;
            memcpy(&v, b, 4), write32(off, v), b = (u8 *)b + 4, off += 4, n -= 4;
        } else {
            u32 v = read32(off & ~3u);
            memcpy((u8 *)&v + (off & 3), b, 1), write32(off & ~3u, v), b = (u8 *)b + 1, off++, n--;
        }
    }
}

/* ---- suspend: controller registers and rings ("xhci2" v2, plus legacy "xhci" compatibility) ---- */
enum { XHCI_SNAP_VER = 2, SNAP_PORTS = 4 }; // ports 5 to 8 are in a record of their own, "xhcipads"
typedef struct { u32 version, conn, portsc[XHCI_PADS], portpmsc[XHCI_PADS], porthlpr[XHCI_PADS]; } XhciPadState;
typedef struct { // pre-multi-port layout: single connection, no tablet
    u32 status, usb_cmd, dnctrl, config, portsc[SNAP_PORTS], portpmsc[SNAP_PORTS], porthlpr[SNAP_PORTS];
    u64 cmd_base, cmd_ptr, dcbaap, erstba, erdp, connection;
    int cmd_cycle, running, ev_cycle, ev_pending;
    u32 iman_ip, iman_ie, imod, erstsz, ehb, ev_seg, ev_off;
    int used[XHCI_SLOTS + 1], state[XHCI_SLOTS + 1];
} XhciStateLegacy;
typedef struct {
    u32 version, has_tablet, legacy_ports;
    u32 status, usb_cmd, dnctrl, config, portsc[SNAP_PORTS], portpmsc[SNAP_PORTS], porthlpr[SNAP_PORTS];
    u64 cmd_base, cmd_ptr, dcbaap, erstba, erdp;
    u64 tablet_conn, host_conn;
    int tablet_slot, host_slot;
    int cmd_cycle, running, ev_cycle, ev_pending;
    u32 iman_ip, iman_ie, imod, erstsz, ehb, ev_seg, ev_off;
    int used[XHCI_SLOTS + 1], state[XHCI_SLOTS + 1], kind[XHCI_SLOTS + 1], port[XHCI_SLOTS + 1];
} XhciState2;
void xhci_save(Snap *s) {
    XhciState2 x = {XHCI_SNAP_VER, (u32)!!tablet, (u32)!!legacy_mode,
                    status, usb_cmd, dnctrl, config, {0}, {0}, {0}, cmd_base, cmd_ptr, dcbaap, erstba, erdp,
                    tablet_conn, host_conn, tablet_slot, host_slot,
                    cmd_cycle, running, ev_cycle, ev_pending, iman_ip, iman_ie, imod, erstsz, ehb, ev_seg, ev_off,
                    {0}, {0}, {0}, {0}};
    memcpy(x.portsc, portsc, sizeof x.portsc), memcpy(x.portpmsc, portpmsc, sizeof x.portpmsc), memcpy(x.porthlpr, porthlpr, sizeof x.porthlpr);
    for (int i = 0; i <= XHCI_SLOTS; i++)
        x.used[i] = slots[i].used, x.state[i] = slots[i].state, x.kind[i] = slots[i].kind, x.port[i] = slots[i].port;
    SNAP_PUT(s, "xhci2", x);
    if (!pads) return;
    XhciPadState p = {.version = 1};
    for (int i = 0; i < XHCI_PADS; i++)
        p.conn |= (u32)!!pad_conn[i] << i, p.portsc[i] = portsc[PORT_PAD + i], p.portpmsc[i] = portpmsc[PORT_PAD + i], p.porthlpr[i] = porthlpr[PORT_PAD + i];
    SNAP_PUT(s, "xhcipads", p);
}
// A guest that was suspended before there were ports 5 to 8 does not get them until it starts again.
static void load_pads(Snap *s) {
    XhciPadState p;
    pads = snap_size(s, "xhcipads") && SNAP_GET(s, "xhcipads", p) && p.version == 1;
    for (int i = 0; i < XHCI_PADS; i++) {
        int port = PORT_PAD + i;
        pad_reset(i), pad_slot[i] = pad_conn[i] = 0;
        portsc[port] = P_PP | (5 << 5), portpmsc[port] = porthlpr[port] = 0;
        if (!pads) continue;
        portsc[port] = p.conn >> i & 1 ? P_PP | P_CSC | (5 << 5) : p.portsc[i]; // unplugged; xhci_poll plugs it in again
        portpmsc[port] = p.portpmsc[i], porthlpr[port] = p.porthlpr[i];
    }
}
static int pads_snap_ok(Snap *s) {
    XhciPadState p;
    return !snap_size(s, "xhcipads") || (SNAP_GET(s, "xhcipads", p) && p.version == 1);
}
int xhci_snap_ok(Snap *s) {
    if (!s || !pads_snap_ok(s)) return 0;
    if (snap_size(s, "xhci2")) {
        XhciState2 x;
        return SNAP_GET(s, "xhci2", x) && x.version == XHCI_SNAP_VER && x.has_tablet <= 1 && x.legacy_ports <= 1;
    }
    XhciStateLegacy l;
    return SNAP_GET(s, "xhci", l);
}
int xhci_load(Snap *s) {
    if (!pads_snap_ok(s)) return 0;
    if (snap_size(s, "xhci2")) {
        XhciState2 x;
        if (!SNAP_GET(s, "xhci2", x) || x.version != XHCI_SNAP_VER || x.has_tablet > 1 || x.legacy_ports > 1)
            return 0; // wrong size or version: refuse cleanly without altering state
        for (int i = 1; i <= XHCI_SLOTS; i++)
            drop_eps(i, 1);
        hid_reset();
        tablet = !!x.has_tablet;
        legacy_mode = !tablet && !!x.legacy_ports;
        status = x.status, usb_cmd = x.usb_cmd, dnctrl = x.dnctrl, config = x.config;
        cmd_base = x.cmd_base, cmd_ptr = x.cmd_ptr, dcbaap = x.dcbaap, erstba = x.erstba, erdp = x.erdp;
        cmd_cycle = !!x.cmd_cycle, running = !!x.running, ev_cycle = !!x.ev_cycle, ev_pending = !!x.ev_pending;
        iman_ip = !!x.iman_ip, iman_ie = !!x.iman_ie, imod = x.imod, erstsz = x.erstsz > 16 ? 16 : x.erstsz, ehb = !!x.ehb;
        ev_seg = x.ev_seg < erstsz ? x.ev_seg : 0, ev_off = x.ev_off; // post_event checks the offset against the segment
        memcpy(portsc, x.portsc, sizeof x.portsc), memcpy(portpmsc, x.portpmsc, sizeof x.portpmsc), memcpy(porthlpr, x.porthlpr, sizeof x.porthlpr);
        load_pads(s);
        for (int i = 0; i <= XHCI_SLOTS; i++) {
            memset(slots[i].ep, 0, sizeof slots[i].ep);
            slots[i].used = !!x.used[i], slots[i].state = x.state[i] & 3;
            slots[i].kind = DEV_NONE, slots[i].port = 0;
            int known = x.kind[i] == DEV_TABLET || x.kind[i] == DEV_HOST || pad_kind(x.kind[i]);
            slots[i].detached = slots[i].used && slots[i].state >= 2 && known;
        }
        tablet_slot = host_slot = 0, outstanding = 0, conn_posted = 0;
        tablet_conn = 0, host_conn = 0; // xhci_poll reconnects tablet (after CSC clear) and any current host device
        if (tablet && x.tablet_conn)
            portsc[PORT_TABLET] = P_PP | P_CSC | (5 << 5);
        if (x.host_conn) {
            int p = host_port(x.host_conn);
            portsc[p] = P_PP | P_CSC | (5 << 5);
        }
        update_tablet_active();
        deliver(); // a pending interrupt at suspend is raised again
        return 1;
    }
    XhciStateLegacy l;
    if (!SNAP_GET(s, "xhci", l))
        return 0; // missing or wrong-sized legacy record: refuse cleanly without altering state
    for (int i = 1; i <= XHCI_SLOTS; i++)
        drop_eps(i, 1);
    hid_reset();
    tablet = 0;      // keep tablet off for the rest of this resumed run; next cold boot gets it
    legacy_mode = 1; // USB 2.0 passthrough stays on port 1, matching the old controller
    status = l.status, usb_cmd = l.usb_cmd, dnctrl = l.dnctrl, config = l.config;
    cmd_base = l.cmd_base, cmd_ptr = l.cmd_ptr, dcbaap = l.dcbaap, erstba = l.erstba, erdp = l.erdp;
    cmd_cycle = !!l.cmd_cycle, running = !!l.running, ev_cycle = !!l.ev_cycle, ev_pending = !!l.ev_pending;
    iman_ip = !!l.iman_ip, iman_ie = !!l.iman_ie, imod = l.imod, erstsz = l.erstsz > 16 ? 16 : l.erstsz, ehb = !!l.ehb;
    ev_seg = l.ev_seg < erstsz ? l.ev_seg : 0, ev_off = l.ev_off;
    memcpy(portsc, l.portsc, sizeof l.portsc), memcpy(portpmsc, l.portpmsc, sizeof l.portpmsc), memcpy(porthlpr, l.porthlpr, sizeof l.porthlpr);
    load_pads(s);
    for (int i = 0; i <= XHCI_SLOTS; i++) {
        memset(slots[i].ep, 0, sizeof slots[i].ep);
        slots[i].used = !!l.used[i], slots[i].state = l.state[i] & 3;
        slots[i].kind = DEV_NONE, slots[i].port = 0, slots[i].detached = 0;
    }
    tablet_slot = host_slot = 0, outstanding = 0, conn_posted = 0;
    tablet_conn = 0, host_conn = 0;
    if (l.connection) {
        int p = host_port(l.connection); // port 1 for USB 2.0, port 3 for SuperSpeed (legacy layout)
        portsc[p] = P_PP | P_CSC | (5 << 5);
    }
    update_tablet_active();
    deliver();
    return 1;
}
