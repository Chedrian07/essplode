// SPDX-License-Identifier: GPL-3.0-only
// make build/bench_davnet && build/bench_davnet. A fake Windows guest (64 KiB window,
// window scale 0, MSS 1460, delayed ACK: every 2nd segment or 200 ms) drives net.c+dav.c:
// (a) GET 32 MiB, (b) PUT 32 MiB, (c) 500x PROPFIND+GET 4 KiB on one keep-alive connection.
// Env: BENCH_SIZE (MiB, 32), BENCH_REQS (500), BENCH_LOSS (drop every Nth in-order segment, 0=off),
// BENCH_RXN (RX descriptors, 1024), BENCH_DACK_MS (200).
#include "../src/net.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { RX = 0x2800, TX = 0x3800, RX_DESC = 0x1000, TX_DESC = 0x8000, RXBUF = 0x100000, TXBUF = 0x400000, RXBUF_SZ = 2048 };
enum { TXN = 1024, TXBATCH = 64, BLOCK = 1 << 20, GUEST = 0x0a00020f, GW = 0x0a000202, GPORT = 40000 };
#define RAM_SIZE (8u << 20)
#define MS 1000000ull

static u8 *ram, *pattern, pci[256];
static CPU cpu;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int kicked;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_lock(void) { pthread_mutex_lock(&lock); }
void pc_unlock(void) { pthread_mutex_unlock(&lock); }
void pc_kick(void) { kicked = 1, pthread_cond_signal(&cond); }
void pc_irq(int n, int level) { assert(n == 20 && level <= 1); }
void pc_msi(u64 a, u32 v) { (void)a, (void)v; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
void net_test_output(const u8 *b, int n) { (void)b, (void)n; }

static u32 rd(int r) { u32 v; net_mmio(0, r, &v, 4, 0); return v; }
static void wr(int r, u32 v) { net_mmio(0, r, &v, 4, 1); }
static u16 word(const u8 *p) { return p[0] << 8 | p[1]; }
static u32 dword(const u8 *p) { return (u32)word(p) << 16 | word(p + 2); }
static void w(u8 *p, u16 v) { p[0] = v >> 8, p[1] = v; }
static void d(u8 *p, u32 v) { w(p, v >> 16), w(p + 2, v); }
static u16 csum(const u8 *p, int n, u32 s) {
    for (int i = 0; i < n; i++)
        s += p[i] << (i & 1 ? 0 : 8);
    while (s > 65535)
        s = (s >> 16) + (s & 65535);
    return (u16)~s;
}

static int nrx = 1024, loss_every, dack_ms = 200;
static u64 big_size = 32ull << 20;
static int nreq_default = 500;
static u32 rx_cons, tx_next;
static u32 snd_isn, snd_una, snd_nxt, snd_wnd = 65535, rcv_nxt, server_shift, server_mss = 1460;
static int established, pending_ack;
static u64 ack_due, phase_t0;
static struct { u64 waits, timeouts, ack_imm, ack_delayed, ack_piggy, dupack, loss_drop, ooo_drop,
                 rx_segs, rx_bytes, rx_ack, tx_segs, tx_bytes, winblock; } bc;
static u32 conn_base, last_loss;
static u8 ooo[1 << 16], ooo_map[1 << 16];
static u32 ooo_base, ooo_bytes;
static int ooo_valid;
static char req_hdr[1024];
static int req_hlen, want_status, verify_resp, req_done;
static u64 req_body, req_sent;
static char resp_hb[4096];
static int resp_hblen, resp_hdr_done, resp_status;
static long long resp_clen;
static u64 body_got, resp_done_ns;

static void setup_nic(void) {
    for (int i = 0; i < nrx; i++)
        *(u64 *)(ram + RX_DESC + i * 16) = RXBUF + i * RXBUF_SZ;
    rx_cons = tx_next = 0;
    wr(RX, RX_DESC), wr(RX + 8, nrx * 16), wr(RX + 24, nrx - 1);
    wr(0x100, 0x4008002);
    wr(TX, TX_DESC), wr(TX + 8, TXN * 16), wr(0x400, 2);
}
static u8 *tx_frame(u32 idx) { return ram + TXBUF + idx * RXBUF_SZ; }
static u8 *make_tcp(u8 *b, int flags, u32 seq, u32 ack, int win, int opt, int plen) {
    memset(b, 0, 14 + 40 + opt);
    memcpy(b, "\2SF\0\0\2\2SF\0\0\1", 12);
    w(b + 12, 0x800);
    u8 *ip = b + 14, *t = b + 34;
    ip[0] = 0x45, w(ip + 2, 40 + opt + plen), w(ip + 4, (u16)(seq + plen)), w(ip + 6, 0x4000);
    ip[8] = 64, ip[9] = 6, d(ip + 12, GUEST), d(ip + 16, GW);
    w(ip + 10, csum(ip, 20, 0));
    w(t, GPORT), w(t + 2, 80), d(t + 4, seq), d(t + 8, ack);
    t[12] = (u8)((20 + opt) / 4 << 4), t[13] = (u8)flags, w(t + 14, (u16)win);
    if (opt == 8) { // MSS 1460, window scale 0, as in the task's Windows guest
        d(t + 20, 0x020405b4);
        d(t + 24, 0x01030300);
    }
    return t;
}
static void build_desc(u32 idx, u32 len, int last) {
    u32 *dsc = (void *)(ram + TX_DESC + idx * 16);
    u64 addr = TXBUF + idx * RXBUF_SZ;
    memcpy(dsc, &addr, 8);
    dsc[2] = 0x03000000u | len | (last ? 0x08000000u : 0);
    dsc[3] = 0;
}
static void trigger_tx(u32 tail) { wr(TX + 24, tail); }
static void send_ack(int delayed) {
    u32 idx = tx_next;
    make_tcp(tx_frame(idx), 0x10, snd_nxt, rcv_nxt, 65535, 0, 0);
    build_desc(idx, 54, 1);
    tx_next = (tx_next + 1) % TXN;
    pending_ack = 0;
    if (delayed) bc.ack_delayed++;
    else bc.ack_imm++;
    trigger_tx(tx_next);
}
static void send_syn(void) {
    snd_isn = 0x23456781u;
    snd_una = snd_nxt = snd_isn + 1;
    u32 idx = tx_next;
    make_tcp(tx_frame(idx), 0x02, snd_isn, 0, 65535, 8, 0);
    build_desc(idx, 62, 1);
    tx_next = (tx_next + 1) % TXN;
    trigger_tx(tx_next);
}
static void fill_out(u64 off, u8 *dst, int n) {
    if (off < (u64)req_hlen) {
        int k = req_hlen - (int)off;
        if (k > n) k = n;
        memcpy(dst, req_hdr + off, (size_t)k);
        dst += k, off += k, n -= k;
    }
    while (n > 0) {
        size_t po = (size_t)((off - (u64)req_hlen) & (BLOCK - 1));
        int k = BLOCK - (int)po;
        if (k > n) k = n;
        memcpy(dst, pattern + po, (size_t)k);
        dst += k, off += (u64)k, n -= k;
    }
}
static int send_data(void) {
    u64 total = (u64)req_hlen + req_body;
    if (req_sent >= total)
        return 0;
    s32 avail = (s32)(snd_una + snd_wnd - snd_nxt);
    if (avail <= 0) {
        bc.winblock++;
        return 0;
    }
    int seg = server_mss < 1460 ? (int)server_mss : 1460;
    int sent = 0, nseg = 0;
    u32 start = tx_next;
    while (req_sent < total && avail > 0 && nseg < TXBATCH) {
        int len = seg;
        if ((u64)len > total - req_sent) len = (int)(total - req_sent);
        if (len > avail) len = avail;
        if (len <= 0) break;
        u32 idx = tx_next;
        u8 *t = make_tcp(tx_frame(idx), 0x18, snd_nxt, rcv_nxt, 65535, 0, len);
        fill_out(req_sent, t + 20, len);
        build_desc(idx, (u32)(54 + len), 0);
        tx_next = (tx_next + 1) % TXN;
        snd_nxt += (u32)len, req_sent += (u64)len, avail -= len;
        nseg++, sent += len;
        bc.tx_segs++, bc.tx_bytes += (u64)len;
    }
    if (!nseg)
        return 0;
    ((u32 *)(ram + TX_DESC + ((start + nseg - 1) % TXN) * 16))[2] |= 0x08000000u;
    if (pending_ack) { // the data segment piggybacks the ACK
        pending_ack = 0;
        bc.ack_piggy++;
    }
    trigger_tx(tx_next);
    return sent;
}

static int verify_body(const u8 *p, int n) {
    while (n > 0) {
        size_t off = (size_t)(body_got & (BLOCK - 1));
        int k = BLOCK - (int)off;
        if (k > n) k = n;
        if (memcmp(p, pattern + off, (size_t)k)) return 0;
        p += k, n -= k, body_got += (u64)k;
    }
    return 1;
}
static void finish_req(void) {
    if (!req_done) {
        req_done = 1;
        resp_done_ns = host_ns();
    }
}
static void feed_response(const u8 *p, int n) {
    while (n > 0) {
        if (!resp_hdr_done) {
            int c = *p++;
            n--;
            assert(resp_hblen + 1 < (int)sizeof resp_hb);
            resp_hb[resp_hblen++] = (char)c;
            if (resp_hblen >= 4 && !memcmp(resp_hb + resp_hblen - 4, "\r\n\r\n", 4)) {
                resp_hb[resp_hblen] = 0;
                resp_hdr_done = 1;
                char *sp = strchr(resp_hb, ' ');
                resp_status = sp ? atoi(sp + 1) : 0;
                char *cl = strcasestr(resp_hb, "Content-Length:");
                resp_clen = cl ? atoll(cl + 15) : 0;
                assert(resp_status == want_status);
                if (!resp_clen)
                    finish_req();
            }
        } else {
            int k = n;
            if (body_got + (u64)k > (u64)resp_clen)
                k = (int)((u64)resp_clen - body_got);
            if (k > 0) {
                if (verify_resp)
                    assert(verify_body(p, k));
                else
                    body_got += (u64)k;
                p += k, n -= k;
            }
            if (body_got == (u64)resp_clen)
                finish_req();
            if (k <= 0)
                n = 0;
        }
    }
}
static void handle_tcp(const u8 *b, int len) {
    if (len < 54 || word(b + 12) != 0x800) return;
    const u8 *ip = b + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 6) return;
    int ihl = (ip[0] & 15) * 4, iplen = word(ip + 2);
    if (ihl < 20 || iplen > len - 14) return;
    const u8 *t = ip + ihl;
    int th = (t[12] >> 4) * 4;
    if (th < 20 || ihl + th > iplen) return;
    int flags = t[13], plen = iplen - ihl - th;
    u32 seq = dword(t + 4), ack = dword(t + 8);
    int win = word(t + 14);
    if ((flags & 0x12) == 0x12 && !established) {
        rcv_nxt = seq + 1;
        conn_base = rcv_nxt, last_loss = 0, ooo_valid = 0, ooo_bytes = 0;
        for (int i = 20; i < th;) {
            int kind = t[i++];
            if (!kind) break;
            if (kind == 1) continue;
            if (i >= th) break;
            int olen = t[i++];
            if (olen < 2 || i + olen - 2 > th) break;
            if (kind == 2 && olen == 4) server_mss = word(t + i);
            if (kind == 3 && olen == 3) server_shift = t[i];
            i += olen - 2;
        }
        snd_una = snd_nxt = snd_isn + 1;
        snd_wnd = 65535u << server_shift;
        established = 1;
        send_ack(0);
        return;
    }
    if (!established) return;
    if (flags & 0x10) {
        if ((s32)(ack - snd_una) > 0 && (s32)(ack - snd_nxt) <= 0)
            snd_una = ack;
        snd_wnd = (u32)win << server_shift;
    }
    if (plen <= 0) {
        bc.rx_ack++;
        return;
    }
    bc.rx_segs++;
    bc.rx_bytes += (u64)plen;
    if ((s32)(seq - rcv_nxt) < 0) {
        int skip = (int)(rcv_nxt - seq);
        if (skip >= plen) return;
        t += skip, plen -= skip, seq += (u32)skip;
    }
    if ((s32)(seq - rcv_nxt) > 0) { // out of order: buffer it (Windows does), dup ACK at once
        if (!ooo_valid) {
            ooo_valid = 1, ooo_base = rcv_nxt, ooo_bytes = 0;
            memset(ooo_map, 0, sizeof ooo_map);
        }
        u32 off = seq - ooo_base;
        if (off + (u32)plen <= sizeof ooo) {
            if (!ooo_map[off]) {
                memcpy(ooo + off, t + th, (size_t)plen);
                memset(ooo_map + off, 1, (size_t)plen);
                ooo_bytes += (u32)plen;
            }
            bc.ooo_drop++;
        }
        bc.dupack++;
        send_ack(0);
        return;
    }
    if (loss_every && seq != last_loss && ((seq - conn_base) / 1460) % (u32)loss_every == (u32)loss_every - 1) {
        last_loss = seq; // simulated NIC drop: gap, later dup ACKs; a retransmit of it passes
        bc.loss_drop++;
        return;
    }
    rcv_nxt += (u32)plen;
    feed_response(t + th, plen);
    int drained = 0;
    if (ooo_valid) {
        for (u32 i = 0; i < rcv_nxt - ooo_base && i < sizeof ooo; i++)
            if (ooo_map[i])
                ooo_map[i] = 0, ooo_bytes--;
        while (rcv_nxt - ooo_base < sizeof ooo && ooo_map[rcv_nxt - ooo_base]) {
            u32 off = rcv_nxt - ooo_base, run = 1;
            while (off + run < sizeof ooo && ooo_map[off + run])
                run++;
            feed_response(ooo + off, (int)run);
            memset(ooo_map + off, 0, run);
            ooo_bytes -= run;
            rcv_nxt += run;
            drained += (int)run;
        }
        if (!ooo_bytes)
            ooo_valid = 0;
    }
    if (!pending_ack)
        ack_due = host_ns() + (u64)dack_ms * MS;
    pending_ack++;
    if (pending_ack >= 2 || (flags & 1) || drained)
        send_ack(0);
}
static int drain_rx(void) {
    int done = 0, last = -1;
    u32 head = rd(RX + 16);
    while (rx_cons != head) {
        u32 idx = rx_cons;
        u32 *desc = (void *)(ram + RX_DESC + idx * 16);
        u32 addr = (u32)(*(u64 *)desc);
        int len = (int)(desc[2] & 65535);
        int st = (int)(desc[3] & 3);
        if (st == 3 && len >= 60 && len <= 1518) {
            handle_tcp(ram + addr, len);
            done++;
        }
        rx_cons = (rx_cons + 1) % nrx;
        last = (int)idx;
        if ((done & 31) == 0 && last >= 0)
            wr(RX + 24, (u32)last);
        head = rd(RX + 16);
    }
    if (last >= 0)
        wr(RX + 24, (u32)last);
    return done;
}
static void wait_poll(void) {
    bc.waits++;
    if (!kicked) {
        u64 now = host_ns();
        u64 until = pending_ack && ack_due > now ? ack_due : now + 1000 * MS;
        u64 rel = until - now;
        struct timespec ts = {(time_t)(rel / 1000000000ull), (long)(rel % 1000000000ull)};
        if (pthread_cond_timedwait_relative_np(&cond, &lock, &ts))
            bc.timeouts++;
    }
    kicked = 0;
    net_poll();
}
static void loop_until(int want_established) {
    for (;;) {
        int progress = drain_rx();
        if (pending_ack && host_ns() >= ack_due) {
            send_ack(1);
            progress++;
        }
        if (established)
            progress += send_data();
        if (want_established ? established : req_done)
            return;
        if (host_ns() - phase_t0 > 240000000000ull) {
            fprintf(stderr, "bench_davnet: phase watchdog (240 s)\n");
            exit(2);
        }
        if (!progress)
            wait_poll();
    }
}
static void reset_guest(void) {
    established = pending_ack = 0;
    snd_una = snd_nxt = snd_wnd = 0;
    server_shift = 0;
    server_mss = 1460;
    ooo_valid = 0;
    memset(&bc, 0, sizeof bc);
}
static void reset_resp(int status, int verify) {
    resp_hblen = resp_status = resp_hdr_done = req_done = verify_resp = 0;
    resp_clen = 0;
    body_got = 0;
    resp_done_ns = 0;
    want_status = status;
    verify_resp = verify;
    req_sent = 0;
}
static u64 snap0[NS_NSTAT];
static const char *stat_names[NS_NSTAT] = {"timer_arm", "retry_fire", "retry_resend1seg",
    "retry_persist", "retry_synack", "retry_pump", "retry_fin", "pump_winblock",
    "pump_rxblock", "rx_miss_drop", "rx_miss_nodesc", "tcp_ready_capfull",
    "flush_block", "fwd_queued", "poll_timeout", "poll_ready",
    "imm_ack_guestdata", "dupack_seen", "guestdata_trunc", "tcp_ready_calls",
    "fast_rexmit"};
static void take_snap(void) { memcpy(snap0, net_stats, sizeof snap0); }
static void print_stats(const char *tag) {
    printf("  net.c counters [%s]", tag);
    int any = 0;
    for (int i = 0; i < NS_NSTAT; i++) {
        u64 v = net_stats[i] - snap0[i];
        if (v) {
            printf("%s %s=%llu", any ? "," : "", stat_names[i], (unsigned long long)v);
            any = 1;
        }
    }
    printf("%s\n", any ? "" : " (none)");
    printf("  guest: waits %llu (deadline expiries %llu), ACK imm %llu delayed200ms %llu piggyback %llu, "
           "dupACK sent %llu, loss drops %llu, ooo buffered %llu, winblock-loops %llu\n",
           (unsigned long long)bc.waits, (unsigned long long)bc.timeouts, (unsigned long long)bc.ack_imm,
           (unsigned long long)bc.ack_delayed, (unsigned long long)bc.ack_piggy, (unsigned long long)bc.dupack,
           (unsigned long long)bc.loss_drop, (unsigned long long)bc.ooo_drop, (unsigned long long)bc.winblock);
    printf("  guest tcp: rx %llu segs/%llu bytes, rx ACK-only %llu, tx %llu segs/%llu bytes\n",
           (unsigned long long)bc.rx_segs, (unsigned long long)bc.rx_bytes, (unsigned long long)bc.rx_ack,
           (unsigned long long)bc.tx_segs, (unsigned long long)bc.tx_bytes);
}
static void run_big(int put) {
    char hdr[256];
    if (put) {
        int n = snprintf(hdr, sizeof hdr,
                         "PUT /put.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nContent-Length: %llu\r\nConnection: keep-alive\r\n\r\n",
                         (unsigned long long)big_size);
        memcpy(req_hdr, hdr, (size_t)n), req_hlen = n, req_body = big_size;
        reset_resp(201, 0);
    } else {
        const char *g = "GET /get.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nConnection: keep-alive\r\n\r\n";
        memcpy(req_hdr, g, strlen(g)), req_hlen = (int)strlen(g), req_body = 0;
        reset_resp(200, 1);
    }
    setup_nic();
    take_snap();
    phase_t0 = host_ns();
    send_syn();
    loop_until(0);
    u64 el = host_ns() - phase_t0;
    double sec = (double)el / 1e9, mb = (double)big_size / (1024.0 * 1024.0);
    printf("%s %llu MiB: %.3f s, %.2f MiB/s (status %d, body %llu)\n", put ? "PUT" : "GET",
           (unsigned long long)(big_size >> 20), sec, mb / sec, resp_status, (unsigned long long)body_got);
    print_stats(put ? "PUT" : "GET");
}
static void run_small(int pairs) {
    const char *dir = getenv("SHARE");
    (void)dir;
    setup_nic();
    take_snap();
    phase_t0 = host_ns();
    send_syn();
    req_hlen = 0, req_body = 0, req_sent = 0;
    reset_resp(200, 0);
    loop_until(1);
    u64 t_all0 = host_ns();
    u64 lat_total = 0, lat_min = ~0ull, lat_max = 0;
    int over5 = 0, over50 = 0, over190 = 0;
    char hdr[256];
    for (int i = 0; i < pairs; i++) {
        for (int step = 0; step < 2; step++) {
            if (!step) {
                int n = snprintf(hdr, sizeof hdr,
                                 "PROPFIND /small.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nDepth: 0\r\nContent-Length: 0\r\nConnection: keep-alive\r\n\r\n");
                memcpy(req_hdr, hdr, (size_t)n), req_hlen = n, req_body = 0;
                reset_resp(207, 0);
            } else {
                const char *g = "GET /small.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nConnection: keep-alive\r\n\r\n";
                memcpy(req_hdr, g, strlen(g)), req_hlen = (int)strlen(g), req_body = 0;
                reset_resp(200, 1);
                phase_t0 = host_ns();
            }
            u64 t0 = host_ns();
            phase_t0 = t0;
            loop_until(0);
            u64 lat = resp_done_ns - t0;
            if (step == 1) {
                lat_total += lat;
                if (lat < lat_min) lat_min = lat;
                if (lat > lat_max) lat_max = lat;
                if (lat > 5 * MS) over5++;
                if (lat > 50 * MS) over50++;
                if (lat > 190 * MS) over190++;
            }
        }
    }
    u64 el = host_ns() - t_all0;
    double sec = (double)el / 1e9;
    double mb = (double)pairs * 4096 / (1024.0 * 1024.0);
    printf("SMALL %d pairs (PROPFIND+GET 4 KiB, one connection): %.3f s, %.2f MiB/s of GET bodies\n", pairs, sec, mb / sec);
    printf("  GET latency: avg %.3f ms min %.3f max %.3f (n=%d, >5ms %d, >50ms %d, >190ms %d)\n",
           (double)lat_total / pairs / MS, (double)lat_min / MS, (double)lat_max / MS, pairs, over5, over50, over190);
    print_stats("SMALL");
}
static int write_all(int fd, const u8 *p, size_t n) {
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k <= 0) return -1;
        p += k, n -= (size_t)k;
    }
    return 0;
}
static void make_source(const char *path, u64 size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    assert(fd >= 0);
    for (u64 left = size; left;) {
        size_t n = left < BLOCK ? (size_t)left : BLOCK;
        assert(!write_all(fd, pattern, n));
        left -= n;
    }
    assert(!close(fd));
}
static void verify_put(const char *path) {
    struct stat st;
    assert(!stat(path, &st) && (u64)st.st_size == big_size);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    assert(fd >= 0);
    u8 *buf = malloc(BLOCK);
    assert(buf);
    u64 got = 0;
    for (;;) {
        ssize_t n = read(fd, buf, BLOCK);
        if (n < 0) { assert(errno == EINTR); continue; }
        if (!n) break;
        for (ssize_t i = 0; i < n; i++)
            assert(buf[i] == pattern[(size_t)((got + (u64)i) & (BLOCK - 1))]);
        got += (u64)n;
    }
    free(buf);
    close(fd);
    assert(got == big_size);
    printf("PUT file verified: %llu bytes\n", (unsigned long long)got);
}
int main(int argc, char **argv) {
    (void)argc, (void)argv;
    setvbuf(stdout, 0, _IOLBF, 0);
    alarm(900);
    const char *e;
    if ((e = getenv("BENCH_SIZE")) && atoi(e) > 0) big_size = (u64)atoi(e) << 20;
    if ((e = getenv("BENCH_REQS")) && atoi(e) > 0) nreq_default = atoi(e);
    if ((e = getenv("BENCH_LOSS"))) loss_every = atoi(e);
    if ((e = getenv("BENCH_RXN")) && atoi(e) >= 16 && atoi(e) <= 1024) nrx = atoi(e);
    if ((e = getenv("BENCH_DACK_MS")) && atoi(e) >= 0) dack_ms = atoi(e);
    pattern = malloc(BLOCK), ram = calloc(1, RAM_SIZE);
    assert(pattern && ram);
    for (int i = 0; i < BLOCK; i++)
        pattern[i] = (u8)(i * 131 + 7);
    cpu.ram = ram, cpu.ramsize = RAM_SIZE;
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char base[512], getpath[1200], putpath[1200], smallpath[1200];
    snprintf(base, sizeof base, "%s/sfbnet-XXXXXX", tmp);
    assert(mkdtemp(base));
    snprintf(getpath, sizeof getpath, "%s/get.bin", base);
    snprintf(putpath, sizeof putpath, "%s/put.bin", base);
    snprintf(smallpath, sizeof smallpath, "%s/small.bin", base);
    make_source(getpath, big_size);
    make_source(smallpath, 4096);
    setenv("SHARE", base, 1);
    printf("guest: window 65535 scale 0, MSS 1460, delayed ACK every 2nd segment or %d ms; loss_every=%d rx_descs=%d\n",
           dack_ms, loss_every, nrx);
    pc_lock();
    pci[4] = 6, net_test_addr = 0xc0000201;
    net_init(&cpu, pci, 20), net_reset();
    reset_guest();
    run_big(0);
    net_reset();
    reset_guest();
    run_big(1);
    net_reset();
    reset_guest();
    memset(&bc, 0, sizeof bc);
    run_small(nreq_default);
    net_reset();
    pc_unlock();
    net_stop();
    verify_put(putpath);
    unlink(getpath), unlink(putpath), unlink(smallpath), rmdir(base);
    return 0;
}

