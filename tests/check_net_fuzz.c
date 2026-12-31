// SPDX-License-Identifier: GPL-3.0-only
// Fixed-seed guest-frame fuzzer for src/net.c: mutated frames go through the
// 82574L TX descriptors into route(), under ASan/UBSan (see Makefile).
#include "../src/net.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { RAMSZ = 1 << 20, RXDESC = 0x1000, TXDESC = 0x3000, FRAME = 0x8000, RXBUF = 0x40000,
       NRX = 128, NTX = 32, GUESTIP = 0x0a00020f, GATEIP = 0x0a000202, DNSIP = 0x0a000203,
       PEERIP = 0xc0000201, RXREG = 0x2800, TXREG = 0x3800, MAXLOCAL = 16000 };
enum { K_ARP, K_DHCP, K_DNS, K_ICMP, K_UDP, K_TCP, K_FRAG, K_RAW, K_N };
enum { D_LEGACY, D_LEGACY_INS, D_EXT, D_EXT_CKSUM, D_TSO, D_GARBAGE };
static u8 ram[RAMSZ], pci[256], *frame;
static CPU cpu;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int irq, messages, vector, kicked, fuzz_kind, out_frames, rx_frames, epochs;
static u32 rxidx, qtx[2];
static int curq, ipid_ctr = 1, pair_mode = 1, tcp_port = 9999, udp_port = 3456;
static int tcp_listen = -1, udp_srv = -1, echo_started, echo_stop;
static int tcp_pair[2] = {-1, -1}, udp_pair[2] = {-1, -1}, dns_pair[2] = {-1, -1};
static pthread_t echo_thr;
static int hs_on, hs_alive, hs_cap_on, hs_found;
static u16 hs_sport, hs_dport;
static u32 hs_gseq, hs_gnext, hs_hnext, hs_cap_seq;
static u64 rng_state = 0x243f6a8885a308d3ull;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_lock(void) { pthread_mutex_lock(&lock); }
void pc_unlock(void) { pthread_mutex_unlock(&lock); }
void pc_kick(void) { kicked = 1, pthread_cond_signal(&cond); }
void pc_irq(int n, int level) { assert(n == 20); irq = level; }
void pc_msi(u64 a, u32 v) { messages++, vector = v; (void)a; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
void net_test_output(const u8 *b, int n) { (void)b; out_frames += n >= 14; }

static u64 rnd(void) {
    u64 x = rng_state;
    x ^= x >> 12, x ^= x << 25, x ^= x >> 27, rng_state = x;
    return x * 0x2545f4914f6cdd1dull;
}
static int rndn(int n) { return n <= 1 ? 0 : (int)(rnd() % (u64)n); }
static int chance(int pct) { return rndn(100) < pct; }
static u32 rnd32(void) { return (u32)(rnd() >> 16); }
static int picki(const int *v, int n) { return v[rndn(n)]; }
static int pick8(const u8 *v, int n) { return v[rndn(n)]; }
static u16 pick16(const u16 *v, int n) { return v[rndn(n)]; }
static u32 pick32(const u32 *v, int n) { return v[rndn(n)]; }
static const u16 interesting16[] = {0, 1, 2, 3, 7, 8, 9, 14, 15, 16, 17, 19, 20, 21, 24, 28,
                                    34, 40, 41, 42, 54, 60, 64, 100, 255, 256, 512, 1460,
                                    1500, 1514, 4096, 8192, 32768, 49152, 65515, 65535};
static const u8 interesting8[] = {0, 1, 2, 3, 4, 5, 6, 8, 14, 15, 20, 34, 40, 46, 54, 64, 120, 255};
static u16 word(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static u32 dword(const u8 *p) { return (u32)word(p) << 16 | word(p + 2); }
static void w16(u8 *p, u16 v) { p[0] = v >> 8, p[1] = v; }
static void d32(u8 *p, u32 v) { w16(p, v >> 16), w16(p + 2, v); }
static u16 cksum(const u8 *p, int n, u32 s) {
    for (int i = 0; i < n; i++)
        s += p[i] << (i & 1 ? 0 : 8);
    while (s > 65535)
        s = (s >> 16) + (s & 65535);
    return ~s;
}
static void fillpat(u8 *p, int n, int seed) {
    for (int i = 0; i < n; i++)
        p[i] = (u8)(seed + i * 31 + (i >> 3));
}
static void fillrnd(u8 *p, int n) {
    for (int i = 0; i < n; i++)
        p[i] = (u8)rnd();
}
static int safe_dst(u32 ip) {
    static const u32 ok[] = {PEERIP, GATEIP, DNSIP, 0x7f000001, 0, 0xe0000001u, 0xffffffffu, 0x0a000263u};
    for (unsigned i = 0; i < sizeof ok / sizeof *ok; i++)
        if (ip == ok[i])
            return 1;
    return 0;
}
static u32 pick_safe_dst(void) {
    static const u32 v[] = {PEERIP, PEERIP, GATEIP, DNSIP, 0x7f000001, 0xe0000001u, 0x0a000263u};
    return pick32(v, sizeof v / sizeof *v);
}
static u32 rdreg(int r) { u32 v; net_mmio(0, r, &v, 4, 0); return v; }
static void wrreg(int r, u32 v) { net_mmio(0, r, &v, 4, 1); }

static void track_frame(const u8 *b, int n) {
    if (n < 34 || word(b + 12) != 0x800 || (b[14] >> 4) != 4)
        return;
    int ihl = (b[14] & 15) * 4, ilen = word(b + 16);
    if (ihl < 20 || ilen < ihl || 14 + ilen > n)
        return;
    int end = 14 + ilen;
    if (b[23] != 6 || end < 14 + ihl + 20)
        return;
    const u8 *t = b + 14 + ihl;
    int thl = (t[12] >> 4) * 4;
    if (thl < 20 || 14 + ihl + thl > end || !hs_on)
        return;
    if (word(t) != hs_dport || word(t + 2) != hs_sport)
        return;
    u32 seq = dword(t + 4), ack = dword(t + 8);
    int pay = end - (14 + ihl + thl), flags = t[13];
    if (hs_cap_on && (flags & 2) && (flags & 16))
        hs_cap_seq = seq, hs_found = 1;
    if (flags & 4)
        hs_alive = 0;
    if (flags & 16)
        hs_gnext = ack;
    u32 cand = seq + pay + !!(flags & 2) + !!(flags & 1);
    if ((s32)(cand - hs_hnext) >= 0)
        hs_hnext = cand;
}
static void drain_rx(void) {
    for (;;) {
        if (rdreg(RXREG + 16) == rxidx)
            return;
        u8 *desc = ram + RXDESC + rxidx * 16, *buf = ram + RXBUF + rxidx * 2048;
        u64 res;
        memcpy(&res, desc + 8, 8);
        rx_frames++;
        track_frame(buf, (int)(res & 65535));
        u64 addr = RXBUF + (u64)rxidx * 2048;
        memcpy(desc, &addr, 8);
        memset(desc + 8, 0, 8);
        wrreg(RXREG + 24, rxidx);
        rxidx = (rxidx + 1) % NRX;
    }
}
static void wait_ms(int ms) {
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    kicked = 0;
    pthread_cond_timedwait_relative_np(&cond, &lock, &t);
    kicked = 0;
}
static int nonblockfd(int fd) { return fcntl(fd, F_SETFL, O_NONBLOCK); }
static void drain_peer(int fd, int kind) {
    if (fd < 0)
        return;
    u8 buf[8192];
    for (int k = 0; k < 16; k++) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0)
            return;
        int m = (int)n;
        if (kind == K_DNS && m >= 4)
            buf[2] = 0x81, buf[3] = 0x80;
        if (chance(10) && m > 1)
            m = rndn(m);
        int off = 0;
        while (off < m) {
            ssize_t w = write(fd, buf + off, m - off);
            if (w <= 0)
                break;
            off += (int)w;
        }
    }
}
static void *echo_main(void *arg) {
    (void)arg;
    int fds[64], nf = 0;
    u8 buf[16384];
    while (!__atomic_load_n(&echo_stop, __ATOMIC_ACQUIRE)) {
        struct pollfd pf[66];
        int base = 2;
        pf[0] = (struct pollfd){udp_srv, POLLIN, 0};
        pf[1] = (struct pollfd){tcp_listen, POLLIN, 0};
        for (int i = 0; i < nf; i++)
            pf[base + i] = (struct pollfd){fds[i], POLLIN, 0};
        if (poll(pf, base + nf, 20) <= 0)
            continue;
        if (pf[1].revents) {
            int fd;
            while ((fd = accept(tcp_listen, 0, 0)) >= 0) {
                // Reset on close: thousands of connections would otherwise sit in TIME_WAIT and leave the Mac
                // without free ports for the tests that come next (EADDRNOTAVAIL).
                setsockopt(fd, SOL_SOCKET, SO_LINGER, &(struct linger){1, 0}, sizeof(struct linger));
                nonblockfd(fd);
                if (nf < 64)
                    fds[nf++] = fd;
                else
                    close(fd);
            }
        }
        if (pf[0].revents) {
            for (int k = 0; k < 16; k++) {
                struct sockaddr_storage from;
                socklen_t len = sizeof from;
                ssize_t n = recvfrom(udp_srv, buf, sizeof buf, 0, (void *)&from, &len);
                if (n <= 0)
                    break;
                sendto(udp_srv, buf, n, 0, (void *)&from, len);
            }
        }
        for (int i = nf - 1; i >= 0; i--) {
            if (!(pf[base + i].revents))
                continue;
            int fd = fds[i], done = 0;
            for (int k = 0; k < 8 && !done; k++) {
                ssize_t n = read(fd, buf, sizeof buf);
                if (n > 0) {
                    int off = 0;
                    while (off < n) {
                        ssize_t w = write(fd, buf + off, n - off);
                        if (w <= 0)
                            break;
                        off += (int)w;
                    }
                } else if (!n)
                    done = 1;
                else if (errno != EAGAIN && errno != EWOULDBLOCK)
                    done = 1;
                else
                    break;
            }
            if (done) {
                close(fd);
                fds[i] = fds[--nf];
            }
        }
    }
    for (int i = 0; i < nf; i++)
        close(fds[i]);
    return 0;
}
static void service(int unlock) {
    if (unlock) {
        pc_unlock(), usleep(500), pc_lock();
    }
    if (pair_mode)
        drain_peer(tcp_pair[1], K_TCP), drain_peer(udp_pair[1], K_UDP);
    drain_peer(dns_pair[1], K_DNS);
    net_poll();
    drain_rx();
}

/* ---- TX descriptors ---- */
static void post_desc(const u8 desc[16]) {
    int base = TXDESC + curq * 0x400;
    memcpy(ram + base + qtx[curq] * 16, desc, 16);
    qtx[curq] = (qtx[curq] + 1) % NTX;
    wrreg(TXREG + curq * 256 + 24, qtx[curq]); // tail write: transmit() runs here
}
static void make_desc(u8 desc[16], u64 addr, int len, int ext, int eop, int flag4, int ide,
                      int byte10, int byte13) {
    memset(desc, 0, 16);
    memcpy(desc, &addr, 8);
    int b11 = (eop ? 1 : 0) | 2 | (ide ? 8 : 0) | (flag4 ? 4 : 0) | (ext ? 0x20 : 0);
    u32 cmd = (u32)(len & (ext ? 0xfffff : 65535)) | (u32)b11 << 24 | (u32)(byte10 & 255) << 16;
    u32 opts = (u32)(byte13 & 255) << 8;
    memcpy(desc + 8, &cmd, 4);
    memcpy(desc + 12, &opts, 4);
}
static void post_data(u64 addr, int len, int ext, int eop, int flag4, int ide, int byte10, int byte13) {
    u8 desc[16];
    make_desc(desc, addr, len, ext, eop, flag4, ide, byte10, byte13);
    post_desc(desc);
}
static void post_ctx(const u8 ctx[16]) {
    u8 desc[16];
    memcpy(desc, ctx, 16);
    desc[10] &= ~16, desc[11] |= 0x20 | 2;
    if (chance(80))
        desc[11] |= 8;
    post_desc(desc);
}
static void mutate_ctx(u8 *ctx, int tso) {
    static const int at[] = {0, 1, 4, 5, 6, 7};
    if (chance(30))
        ctx[picki(at, 6)] = (u8)pick8(interesting8, sizeof interesting8);
    if (chance(25)) {
        u16 v = pick16(interesting16, sizeof interesting16 / sizeof *interesting16);
        ctx[2] = v, ctx[3] = v >> 8;
    }
    if (chance(25)) {
        u16 v = pick16(interesting16, sizeof interesting16 / sizeof *interesting16);
        ctx[6] = v, ctx[7] = v >> 8;
    }
    if (tso) {
        if (chance(35))
            ctx[13] = (u8)pick8(interesting8, sizeof interesting8);
        if (chance(35)) {
            u16 v = pick16(interesting16, sizeof interesting16 / sizeof *interesting16);
            ctx[14] = v, ctx[15] = v >> 8;
        }
    }
}
static void make_ctx(u8 *ctx, int len, int tso) {
    memset(ctx, 0, 16);
    int ihl = 20;
    if (len > 14 && (frame[14] >> 4) == 4) {
        ihl = (frame[14] & 15) * 4;
        if (ihl < 20)
            ihl = 20;
    }
    int tp = 14 + ihl, lim = len > 0 ? len - 1 : 0;
    ctx[0] = 14, ctx[1] = 24;
    int e1 = tp - 1 < lim ? tp - 1 : lim;
    ctx[2] = e1, ctx[3] = e1 >> 8;
    ctx[4] = tp > 255 ? 255 : tp;
    int e2 = lim;
    if (len >= tp + 6 && frame[23] == 17) {
        int ul = word(frame + tp + 4);
        if (ul >= 8 && tp + ul - 1 < lim)
            e2 = tp + ul - 1;
        ctx[5] = tp + 6 > 255 ? 255 : tp + 6;
    } else if (frame[23] == 1 && len >= tp + 2) {
        ctx[5] = tp + 2 > 255 ? 255 : tp + 2;
    } else {
        ctx[5] = tp + 16 > 255 ? 255 : tp + 16;
    }
    ctx[6] = e2, ctx[7] = e2 >> 8;
    if (tso) {
        int thl = 20;
        if (len >= tp + 20 && frame[23] == 6) {
            thl = (frame[tp + 12] >> 4) * 4;
            if (thl < 20)
                thl = 20;
        }
        ctx[13] = tp + thl > 255 ? 255 : tp + thl;
        u16 mss = chance(60) ? 1460 : pick16(interesting16, sizeof interesting16 / sizeof *interesting16);
        ctx[14] = mss, ctx[15] = mss >> 8;
    }
    mutate_ctx(ctx, tso);
}
static void inject_garbage(int len) {
    static const u64 addrs[] = {FRAME, FRAME + 8, 0, 1, 0x1000, RXBUF, TXDESC, RAMSZ - 16, RAMSZ - 4,
                                RAMSZ, 0xffffffffull, 0x100000000ull + FRAME};
    u64 addr = addrs[rndn(sizeof addrs / sizeof *addrs)];
    if (chance(20))
        addr += rndn(64);
    if (len > 0 && chance(25))
        addr = FRAME + rndn(len + 1);
    int ext = chance(50);
    static const int lens[] = {0, 1, 14, 60, 1514, 65535, 0xfffff, 4096};
    int dlen = picki(lens, sizeof lens / sizeof *lens);
    post_data(addr, dlen, ext, chance(85), chance(35), chance(50),
              ext && chance(85) ? 0x10 : (int)(rnd() & 255), (int)(rnd() & 255));
}
static void inject_mode(int len, int kind, int force) {
    int mode;
    if (force >= 0)
        mode = force;
    else {
        int r = rndn(100);
        mode = r < 42 ? D_LEGACY : r < 54 ? D_EXT : r < 72 ? D_EXT_CKSUM : r < 82 ? D_TSO
               : r < 90 ? D_LEGACY_INS : r < 95 ? D_LEGACY : D_GARBAGE;
        if (mode == D_TSO && kind != K_TCP)
            mode = D_EXT_CKSUM;
    }
    curq = chance(10) ? 1 : 0;
    if (mode == D_GARBAGE) {
        inject_garbage(len);
        drain_rx();
        return;
    }
    int extdata = mode != D_LEGACY && mode != D_LEGACY_INS;
    int opts = 0;
    if (mode == D_EXT_CKSUM || mode == D_TSO) {
        u8 ctx[16];
        make_ctx(ctx, len, mode == D_TSO);
        post_ctx(ctx);
        if (chance(15)) { // a second, possibly stray, context inside the frame
            make_ctx(ctx, len, mode == D_TSO);
            post_ctx(ctx);
        }
        opts = mode == D_EXT_CKSUM ? 1 + rndn(3) : 0;
    }
    int nch = chance(60) ? 1 : chance(60) ? 2 : chance(60) ? 3 : 4;
    int cuts[5] = {0};
    cuts[nch] = len;
    for (int i = 1; i < nch; i++)
        cuts[i] = len ? rndn(len + 1) : 0;
    for (int i = 1; i < nch; i++)
        for (int j = i; j > 0 && cuts[j] < cuts[j - 1]; j--) {
            int t = cuts[j];
            cuts[j] = cuts[j - 1], cuts[j - 1] = t;
        }
    int omit_eop = chance(2);
    int ins_start = 14, ins_at = 24;
    if (kind == K_TCP)
        ins_start = 34, ins_at = 50;
    else if (kind == K_UDP || kind == K_DNS || kind == K_DHCP)
        ins_start = 34, ins_at = 40;
    if (chance(30))
        ins_start = pick8(interesting8, sizeof interesting8);
    if (chance(30))
        ins_at = pick8(interesting8, sizeof interesting8);
    for (int i = 0; i < nch; i++) {
        int last = i == nch - 1, clen = cuts[i + 1] - cuts[i];
        int byte10 = 0, byte13 = 0, flag4 = 0;
        if (extdata) {
            byte10 = 0x10, byte13 = opts;
            flag4 = mode == D_TSO;
        } else if (mode == D_LEGACY_INS && last) {
            byte10 = ins_at, byte13 = ins_start, flag4 = 1;
        }
        post_data(FRAME + cuts[i], clen, extdata, last && !omit_eop, flag4, chance(85), byte10, byte13);
        if (mode == D_EXT_CKSUM && !last && chance(8)) {
            u8 ctx[16];
            make_ctx(ctx, len, 0);
            post_ctx(ctx);
        }
    }
    drain_rx();
}
static void inject(int len, int kind) { inject_mode(len, kind, -1); }

/* ---- frame builders (valid first; mutate() comes later) ---- */
static const u8 guest_mac[6] = {2, 'S', 'F', 0, 0, 1}, router_mac[6] = {2, 'S', 'F', 0, 0, 2},
              bcast_mac[6] = {255, 255, 255, 255, 255, 255};
static u8 *start_ip(int proto, u32 dst, int payload, int frag) {
    memcpy(frame, dst == ~0u ? bcast_mac : router_mac, 6);
    memcpy(frame + 6, guest_mac, 6);
    w16(frame + 12, 0x800);
    u8 *ip = frame + 14;
    ip[0] = 0x45;
    w16(ip + 2, payload + 20);
    w16(ip + 4, ipid_ctr++);
    w16(ip + 6, frag);
    ip[8] = 64, ip[9] = proto;
    d32(ip + 12, GUESTIP);
    d32(ip + 16, dst);
    w16(ip + 10, cksum(ip, 20, 0));
    return ip + 20;
}
static int build_arp(void) {
    static const u32 targets[] = {GATEIP, DNSIP, PEERIP, 0x7f000001};
    memset(frame, 0, 42);
    memcpy(frame, bcast_mac, 6);
    memcpy(frame + 6, guest_mac, 6);
    w16(frame + 12, 0x806);
    w16(frame + 14, 1);
    w16(frame + 16, 0x800);
    frame[18] = 6, frame[19] = 4, frame[20] = chance(85) ? 1 : 2;
    memcpy(frame + 22, guest_mac, 6);
    d32(frame + 28, GUESTIP);
    d32(frame + 38, pick32(targets, sizeof targets / sizeof *targets));
    return 42;
}
static int build_udp(u16 sport, u16 dport, u32 dst, int payload) {
    u8 *p = start_ip(17, dst, 8 + payload, 0x4000);
    w16(p, sport);
    w16(p + 2, dport);
    w16(p + 4, 8 + payload);
    fillpat(p + 8, payload, rndn(256));
    w16(p + 6, cksum(frame + 26, 8 + 8 + payload, 17 + 8 + payload));
    return 34 + 8 + payload;
}
static int build_dns(u16 sport) {
    u8 qname[80];
    int qlen;
    switch (rndn(4)) {
    case 0:
        memcpy(qname, "\3www\7example\3com\0", 17), qlen = 17;
        break;
    case 1:
        qname[0] = 0, qlen = 1;
        break;
    case 2:
        memcpy(qname, "\tlocalhost\0", 11), qlen = 11;
        break;
    default:
        qname[0] = 63;
        memset(qname + 1, 'a', 63), qname[64] = 0, qlen = 65;
    }
    int dnslen = 12 + qlen + 4;
    u8 *p = start_ip(17, DNSIP, 8 + dnslen, 0x4000);
    w16(p, sport);
    w16(p + 2, 53);
    w16(p + 4, 8 + dnslen);
    u8 *d = p + 8;
    w16(d, rnd32());
    w16(d + 2, chance(80) ? 0x100 : 0);
    w16(d + 4, 1);
    w16(d + 6, 0);
    w16(d + 8, chance(15) ? 1 : 0);
    w16(d + 10, chance(15) ? 1 : 0);
    memcpy(d + 12, qname, qlen);
    w16(d + 12 + qlen, picki((int[]){1, 1, 28, 255}, 4));
    w16(d + 14 + qlen, 1);
    w16(p + 6, cksum(frame + 26, 8 + 8 + dnslen, 17 + 8 + dnslen));
    return 42 + dnslen;
}
static int build_dhcp(int type) {
    u8 opts[64];
    int o = 0;
    opts[o++] = 53, opts[o++] = 1, opts[o++] = type;
    if (type == 3 || chance(30)) {
        u8 x[] = {50, 4, 10, 0, 2, 15};
        memcpy(opts + o, x, sizeof x), o += sizeof x;
    }
    {
        u8 x[] = {54, 4, 10, 0, 2, 2, 12, 2, 'f', 'z', 55, 4, 1, 3, 6, 15, 255};
        memcpy(opts + o, x, sizeof x), o += sizeof x;
    }
    int payload = 240 + o;
    u8 *p = start_ip(17, ~0u, 8 + payload, 0x4000);
    w16(p, 68);
    w16(p + 2, 67);
    w16(p + 4, 8 + payload);
    u8 *d = p + 8;
    memset(d, 0, payload);
    d[0] = 1, d[1] = 1, d[2] = 6, d[3] = chance(20) ? 1 : 0;
    d32(d + 4, rnd32());
    if (chance(20))
        d[10] = 0x80;
    if (type != 1)
        d32(d + 12, GUESTIP);
    memcpy(d + 28, guest_mac, 6);
    d32(d + 236, 0x63825363);
    memcpy(d + 240, opts, o);
    w16(p + 6, cksum(frame + 26, 8 + 8 + payload, 17 + 8 + payload));
    return 42 + payload;
}
static int build_icmp(u32 dst, int type, int code, int payload) {
    u8 *p = start_ip(1, dst, payload, 0x4000);
    p[0] = type, p[1] = code;
    w16(p + 4, rnd32());
    w16(p + 6, rnd32());
    fillpat(p + 8, payload > 8 ? payload - 8 : 0, rndn(256));
    w16(p + 2, cksum(p, payload, 0));
    return 34 + payload;
}
static int tcp_options(u8 *dst, int mode) {
    u16 mss = pick16((u16[]){64, 536, 1460, 1460, 1460}, 5);
    switch (mode) {
    case 1:
        dst[0] = 2, dst[1] = 4, dst[2] = mss >> 8, dst[3] = mss;
        return 4;
    case 2:
        dst[0] = 2, dst[1] = 4, dst[2] = mss >> 8, dst[3] = mss, dst[4] = 1;
        dst[5] = 3, dst[6] = 3, dst[7] = rndn(20) < 18 ? rndn(15) : 255;
        dst[8] = dst[9] = dst[10] = dst[11] = 1;
        return 12;
    case 3: {
        u8 x[] = {2, 4, (u8)(mss >> 8), (u8)mss, 4, 2, 1, 3, 3, 2, 1, 1, 1, 1, 1, 1};
        memcpy(dst, x, sizeof x);
        return sizeof x;
    }
    case 4: {
        static const u8 bad[][6] = {{2, 2, 0x5b, 0, 0, 0}, {2, 255, 0x5b, 0x4, 1, 1}, {3, 2, 7, 1, 1, 1},
                                   {2, 4, 0, 0, 0, 0},    {1, 3, 0, 8, 2, 1},   {8, 3, 1, 2, 1, 1}};
        static const int bl[] = {3, 6, 4, 4, 6, 6};
        int k = rndn(6), n = bl[k];
        memcpy(dst, bad[k], n);
        while (n & 3)
            dst[n++] = 1;
        return n;
    }
    default:
        return 0;
    }
}
static int build_tcp(u16 sport, u16 dport, u32 dst, u32 seq, u32 ack, int flags, int win,
                     int payload, int optmode) {
    u8 opts[40];
    int olen = tcp_options(opts, optmode), thl = 20 + olen;
    u8 *p = start_ip(6, dst, thl + payload, 0x4000);
    w16(p, sport);
    w16(p + 2, dport);
    d32(p + 4, seq);
    d32(p + 8, ack);
    p[12] = thl << 2, p[13] = flags;
    w16(p + 14, win);
    fillpat(p + thl, payload, rndn(256));
    if (olen)
        memcpy(p + 20, opts, olen);
    w16(p + 16, cksum(frame + 26, 8 + thl + payload, 6 + thl + payload));
    return 34 + thl + payload;
}
static int pick_payload(void) {
    static const int v[] = {0, 0, 1, 7, 8, 16, 64, 100, 256, 512, 1460, 1460};
    int n = picki(v, sizeof v / sizeof *v);
    if (chance(3))
        n = 3000;
    if (chance(1))
        n = 8000;
    return n;
}
static u32 seq_near(u32 want) {
    static const int d[] = {0, 0, 0, 1, -1, 8, -8, 100, 1460, -1460};
    int r = rndn(100);
    if (r < 55)
        return want;
    if (r < 85)
        return want + picki(d, sizeof d / sizeof *d);
    return rnd32();
}
static int build_tcp_template(void) {
    int nh;
    static const int flagset[] = {2, 16, 24, 18, 17, 1, 4, 20, 0, 255};
    if (hs_on && chance(65)) {
        int r = rndn(100), flags, payload = 0, optmode = 0;
        if (r < 14)
            flags = 2, optmode = 1 + rndn(3);
        else if (r < 22)
            flags = chance(50) ? 4 : 20;
        else if (r < 35)
            flags = 17;
        else {
            flags = chance(60) ? 24 : 16;
            payload = pick_payload();
        }
        return build_tcp(hs_sport, hs_dport, PEERIP, r < 14 && chance(60) ? hs_gseq : seq_near(hs_gnext),
                         seq_near(hs_hnext), flags, picki((int[]){0, 1, 3, 1000, 8192, 65535}, 6),
                         payload, optmode);
    }
    u32 dst;
    u16 dport;
    int r = rndn(100);
    if (r < 58)
        dst = PEERIP, dport = tcp_port;
    else if (r < 73)
        dst = GATEIP, dport = 80;
    else if (r < 83)
        dst = 0x7f000001, dport = tcp_port;
    else if (r < 93)
        dst = DNSIP, dport = 53;
    else
        dst = pick_safe_dst(), dport = picki((int[]){53, 80, 443, 9999}, 4);
    int syn = chance(65);
    int flags = syn ? 2 : picki(flagset, sizeof flagset / sizeof *flagset);
    int payload = (flags & 2 || flags & 4) ? 0 : pick_payload();
    nh = syn ? 1 + rndn(3) : chance(10) ? 4 : 0;
    return build_tcp(1024 + rndn(64000), dport, dst, rnd32(), syn ? 0 : rnd32(), flags,
                     picki((int[]){0, 1000, 8192, 65535}, 4), payload, nh);
}
static int build_udp_template(void) {
    u32 dst;
    u16 dport;
    int r = rndn(100);
    if (r < 55)
        dst = PEERIP, dport = udp_port;
    else if (r < 70)
        dst = DNSIP, dport = 53;
    else if (r < 85)
        dst = GATEIP, dport = picki((int[]){53, 67, 123, 9999}, 4);
    else if (r < 93)
        dst = 0x7f000001, dport = udp_port;
    else
        dst = pick_safe_dst(), dport = picki((int[]){53, 67, 68, 9999}, 4);
    return build_udp(1024 + rndn(64000), dport, dst, pick_payload());
}
static int build_icmp_template(void) {
    static const u32 dsts[] = {GATEIP, GATEIP, DNSIP, PEERIP, 0x7f000001};
    u32 dst = pick32(dsts, sizeof dsts / sizeof *dsts);
    int type = (dst == GATEIP || dst == DNSIP) && chance(80) ? 8
               : picki((int[]){8, 8, 0, 3, 11, 13, 255}, 7);
    static const int lens[] = {8, 8, 16, 32, 64, 256, 1460};
    return build_icmp(dst, type, chance(85) ? 0 : rndn(256), picki(lens, sizeof lens / sizeof *lens));
}
static int build_raw(void) {
    static const int lens[] = {0, 1, 13, 14, 20, 33, 34, 42, 60, 100, 300, 1500, 4000};
    int n = picki(lens, sizeof lens / sizeof *lens);
    fillrnd(frame, n);
    if (n >= 42 && chance(70)) {
        memcpy(frame + 6, guest_mac, 6);
        w16(frame + 12, picki((int[]){0x800, 0x800, 0x800, 0x806, 0x8100, 0x86dd}, 6));
        if (word(frame + 12) == 0x800)
            frame[14] = 0x45;
    }
    return n;
}
static int build_kind(int kind) {
    switch (kind) {
    case K_ARP: return build_arp();
    case K_DHCP: return build_dhcp(picki((int[]){1, 1, 3, 3, 4, 7, 8}, 7));
    case K_DNS: return build_dns(1024 + rndn(64000));
    case K_ICMP: return build_icmp_template();
    case K_UDP: return build_udp_template();
    case K_TCP: return build_tcp_template();
    default: return build_raw();
    }
}

/* ---- mutation ---- */
static void set8(int len, int pos, int v) {
    if (pos >= 0 && pos < len)
        frame[pos] = v;
}
static void set16(int len, int pos, int v) {
    if (pos >= 0 && pos + 1 < len) {
        frame[pos] = v >> 8, frame[pos + 1] = v;
    }
}
static void set32(int len, int pos, u32 v) {
    if (pos >= 0 && pos + 3 < len)
        d32(frame + pos, v);
}
static int protected_pos(int pos, int kind) {
    if (kind == K_TCP && hs_on && chance(75) && pos >= 34 && pos < 46)
        return 1;
    if ((kind == K_UDP || kind == K_DNS) && chance(50) && pos >= 34 && pos < 38)
        return 1;
    return 0;
}
static void targeted(int len, int kind) {
    int pos;
    switch (kind) {
    case K_ARP:
        pos = 14 + rndn(28);
        if (chance(40))
            set16(len, pos, pick16(interesting16, sizeof interesting16 / sizeof *interesting16));
        else
            set8(len, pos, rndn(256));
        break;
    case K_DHCP:
        if (chance(30))
            set8(len, 42 + 236 + rndn(4), rndn(256));
        else if (len > 282)
            set8(len, 282 + rndn(len - 282), rndn(256));
        else
            set8(len, rndn(len ? len : 1), rndn(256));
        break;
    case K_DNS:
        pos = 42 + picki((int[]){0, 2, 4, 6, 8, 10, 12, 20}, 8);
        set16(len, pos, chance(50) ? pick16(interesting16, sizeof interesting16 / sizeof *interesting16)
                                   : rnd32());
        break;
    case K_ICMP:
        set8(len, 34 + picki((int[]){0, 1, 2, 3, 4, 6}, 6), rndn(256));
        break;
    case K_UDP:
        set16(len, 34 + picki((int[]){0, 2, 4, 6}, 4),
              chance(60) ? pick16(interesting16, sizeof interesting16 / sizeof *interesting16) : rnd32());
        break;
    case K_TCP:
        pos = 34 + picki((int[]){12, 13, 14, 16, 18, 20, 21, 22, 24}, 9);
        if (pos == 34 + 14 || pos == 34 + 16 || pos == 34 + 18)
            set16(len, pos, rnd32());
        else
            set8(len, pos, rndn(256));
        break;
    default:
        break;
    }
}
static void ip_targeted(int len) {
    int which = rndn(9);
    if (which == 0)
        set8(len, 14, pick8(interesting8, sizeof interesting8));
    else if (which == 1)
        set16(len, 16, pick16(interesting16, sizeof interesting16 / sizeof *interesting16));
    else if (which == 2)
        set16(len, 20, pick16(interesting16, sizeof interesting16 / sizeof *interesting16));
    else if (which == 3)
        set8(len, 23, picki((int[]){0, 1, 6, 17, 47, 255, 6, 17}, 8));
    else if (which == 4)
        set32(len, 26, chance(80) ? GUESTIP : rnd32());
    else if (which == 5)
        set8(len, 22, rndn(256));
    else if (which == 6)
        set16(len, 18, rnd32());
    else if (which == 7)
        set8(len, 24 + rndn(2), rndn(256));
    else
        set8(len, rndn(6), chance(30) ? 255 : rndn(256));
}
static int mutate(int len, int kind) {
    int count, r = rndn(100);
    count = r < 5 ? 0 : r < 50 ? 1 : r < 80 ? 2 : r < 95 ? 3 + rndn(3) : 6 + rndn(6);
    for (int k = 0; k < count; k++) {
        int a = rndn(12);
        if (a == 10) {
            targeted(len, kind);
            continue;
        }
        if (a == 11) {
            ip_targeted(len);
            continue;
        }
        if (a == 8) {
            if (len > 0) {
                static const int cuts[] = {0, 1, 13, 14, 15, 20, 33, 34, 41, 42, 54, 60, 100};
                int nl = chance(50) ? picki(cuts, sizeof cuts / sizeof *cuts) : rndn(len + 1);
                if (nl < len)
                    len = nl;
            }
            continue;
        }
        if (a == 9) {
            if (len < MAXLOCAL) {
                int add = 1 + rndn(64);
                fillrnd(frame + len, add);
                len += add;
            }
            continue;
        }
        if (!len)
            continue;
        int pos = rndn(len);
        if (protected_pos(pos, kind))
            continue;
        if (a == 0)
            frame[pos] = rndn(256);
        else if (a == 1)
            frame[pos] ^= (u8)(1 << rndn(8));
        else if (a == 2)
            frame[pos] ^= 0xff;
        else if (a == 3)
            set16(len, pos, pick16(interesting16, sizeof interesting16 / sizeof *interesting16));
        else if (a == 4)
            set32(len, pos, rnd32());
        else if (a == 5) {
            int n = 1 + rndn(32);
            if (pos + n <= len)
                memset(frame + pos, 0, n);
        } else if (a == 6) {
            int src = rndn(len), n = 1 + rndn(16);
            if (pos + n <= len && src + n <= len)
                memmove(frame + pos, frame + src, n);
        } else
            frame[pos] = (u8)(frame[pos] + 1 + rndn(16));
    }
    return len;
}
static void sanitize(int len) {
    if (len >= 34 && word(frame + 12) == 0x800 && !safe_dst(dword(frame + 30)))
        d32(frame + 30, pick_safe_dst());
}

/* ---- fragmented IP ---- */
static u8 inner[8192];
static void gen_fragments(void) {
    int kind = picki((int[]){K_UDP, K_UDP, K_ICMP, K_TCP, K_DNS}, 5);
    int proto = kind == K_ICMP ? 1 : kind == K_TCP ? 6 : 17;
    u32 dst = kind == K_ICMP ? (chance(60) ? GATEIP : DNSIP) : kind == K_DNS ? DNSIP : PEERIP;
    int ilen;
    memset(inner, 0, sizeof inner);
    if (kind == K_ICMP) {
        int payload = 8 + picki((int[]){0, 8, 56, 200, 1000}, 5);
        inner[0] = 8;
        w16(inner + 4, rnd32());
        w16(inner + 6, rnd32());
        fillpat(inner + 8, payload - 8, rndn(256));
        w16(inner + 2, cksum(inner, payload, 0));
        ilen = payload;
    } else if (kind == K_TCP) {
        ilen = 24;
        w16(inner, 1024 + rndn(64000));
        w16(inner + 2, tcp_port);
        d32(inner + 4, rnd32());
        inner[12] = 24 << 2, inner[13] = 2;
        w16(inner + 14, 8192);
        inner[20] = 2, inner[21] = 4, inner[22] = 5, inner[23] = 36;
    } else if (kind == K_DNS) {
        int q = 17;
        ilen = 8 + 12 + q + 4;
        w16(inner, 1024 + rndn(64000));
        w16(inner + 2, 53);
        w16(inner + 4, ilen);
        w16(inner + 10, rnd32());
        w16(inner + 12, 0x100);
        w16(inner + 14, 1);
        memcpy(inner + 16, "\3www\7example\3com\0", q);
        w16(inner + 16 + q, 1);
        w16(inner + 18 + q, 1);
    } else {
        int payload = picki((int[]){8, 64, 256, 1200}, 4);
        ilen = 8 + payload;
        w16(inner, 1024 + rndn(64000));
        w16(inner + 2, udp_port);
        w16(inner + 4, ilen);
        fillpat(inner + 8, payload, rndn(256));
    }
    int offs[8], lens[8], nf = 0, off = 0;
    while (off < ilen && nf < 6) {
        int left = ilen - off;
        int chunk = left;
        if (chance(70) && left > 16) {
            chunk = 8 * (1 + rndn(16));
            if (chunk >= left)
                chunk = left;
        }
        offs[nf] = off, lens[nf] = chunk, nf++, off += chunk;
    }
    if (!nf)
        offs[nf] = 0, lens[nf] = ilen, nf = 1;
    int order[8];
    for (int i = 0; i < nf; i++)
        order[i] = i;
    for (int i = nf - 1; i > 0; i--) {
        int j = rndn(i + 1), t = order[i];
        order[i] = order[j], order[j] = t;
    }
    int id = rnd32(), skip = chance(10) ? rndn(nf) : -1, dup = chance(12) ? rndn(nf) : -1;
    for (int oi = 0; oi < nf; oi++) {
        int fi = order[oi];
        if (fi == skip)
            continue;
        int foff = offs[fi], flen = lens[fi], last = foff + flen >= ilen;
        u8 *p = start_ip(proto, dst, flen, last ? foff / 8 : 0x2000 | foff / 8);
        w16(frame + 18, id);
        memcpy(p, inner + foff, flen);
        int len = 34 + flen;
        len = mutate(len, kind);
        sanitize(len);
        inject(len, kind);
        if (fi == dup)
            inject(len, kind);
    }
}

/* ---- setup, priming, handshake ---- */
static void setup_rings(void) {
    memset(ram + RXDESC, 0, NRX * 16);
    memset(ram + TXDESC, 0, 0x800);
    for (int i = 0; i < NRX; i++) {
        u64 a = RXBUF + (u64)i * 2048;
        memcpy(ram + RXDESC + i * 16, &a, 8);
    }
    rxidx = qtx[0] = qtx[1] = 0;
    wrreg(RXREG, RXDESC);
    wrreg(RXREG + 8, NRX * 16);
    wrreg(RXREG + 24, NRX - 1);
    wrreg(TXREG, TXDESC);
    wrreg(TXREG + 8, NTX * 16);
    wrreg(TXREG + 256, TXDESC + 0x400);
    wrreg(TXREG + 256 + 8, NTX * 16);
    wrreg(0x100, 0x4008002);
    wrreg(0x400, 2);
}
static void refresh_one(int pair[2], int type, int *store) {
    if (pair[0] >= 0 && fcntl(pair[0], F_GETFD) >= 0) {
        *store = pair[0];
        return;
    }
    if (pair[1] >= 0)
        close(pair[1]);
    assert(!socketpair(AF_UNIX, type, 0, pair));
    nonblockfd(pair[1]);
    *store = pair[0];
}
static void refresh_pairs(void) {
    if (pair_mode) {
        refresh_one(tcp_pair, SOCK_STREAM, &net_test_tcp);
        refresh_one(udp_pair, SOCK_DGRAM, &net_test_udp);
    } else
        net_test_tcp = net_test_udp = -1;
    refresh_one(dns_pair, SOCK_DGRAM, &net_test_dns);
}
static void prime(void) {
    int len;
    len = build_arp();
    inject_mode(len, K_ARP, D_LEGACY);
    len = build_dhcp(1);
    inject_mode(len, K_DHCP, D_LEGACY);
    len = build_icmp(GATEIP, 8, 0, 16);
    inject_mode(len, K_ICMP, D_LEGACY);
    len = build_dns(5000);
    inject_mode(len, K_DNS, D_LEGACY);
    len = build_udp(5001, udp_port, PEERIP, 8);
    inject_mode(len, K_UDP, D_LEGACY);
    service(1);
}
static void handshake(void) {
    hs_on = hs_alive = hs_found = 0;
    if (!chance(75))
        return;
    hs_on = hs_alive = 1;
    hs_sport = 1024 + rndn(64000);
    hs_dport = tcp_port;
    hs_gseq = rnd32();
    hs_gnext = hs_gseq + 1;
    hs_hnext = 0;
    hs_cap_on = 1;
    int len = build_tcp(hs_sport, hs_dport, PEERIP, hs_gseq, 0, 2, 8192, 0, 3);
    inject_mode(len, K_TCP, D_LEGACY);
    for (int i = 0; i < 30 && !hs_found; i++) {
        wait_ms(5);
        net_poll();
        drain_rx();
    }
    hs_cap_on = 0;
    if (!hs_found) {
        hs_alive = 0;
        return;
    }
    hs_hnext = hs_cap_seq + 1;
    len = build_tcp(hs_sport, hs_dport, PEERIP, hs_gseq + 1, hs_hnext, 16, 65535, 0, 0);
    inject_mode(len, K_TCP, D_LEGACY);
    service(1);
}
static void epoch_start(void) {
    epochs++;
    net_reset();
    refresh_pairs();
    setup_rings();
    hs_on = hs_alive = hs_cap_on = hs_found = 0;
    prime();
    handshake();
    drain_rx();
}
static int bind_loopback(int type, int *port) {
    int fd = socket(AF_INET, type, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(fd, (void *)&a, sizeof a)) {
        close(fd);
        return -1;
    }
    socklen_t n = sizeof a;
    if (getsockname(fd, (void *)&a, &n)) {
        close(fd);
        return -1;
    }
    *port = ntohs(a.sin_port);
    nonblockfd(fd);
    return fd;
}
static void server_init(void) {
    if (getenv("NET_FUZZ_PAIRS"))
        return;
    tcp_listen = bind_loopback(SOCK_STREAM, &tcp_port);
    if (tcp_listen >= 0 && listen(tcp_listen, 128))
        close(tcp_listen), tcp_listen = -1;
    if (tcp_listen >= 0) {
        udp_srv = bind_loopback(SOCK_DGRAM, &udp_port);
        if (udp_srv < 0)
            close(tcp_listen), tcp_listen = -1;
    }
    if (tcp_listen < 0)
        return;
    pair_mode = 0;
    if (pthread_create(&echo_thr, 0, echo_main, 0)) {
        close(tcp_listen), close(udp_srv);
        tcp_listen = udp_srv = -1;
        pair_mode = 1;
        tcp_port = 9999, udp_port = 3456;
        return;
    }
    echo_started = 1;
}

int main(int argc, char **argv) {
    double secs = 10;
    u64 max_iter = 0;
    if (argc > 1)
        secs = strtod(argv[1], 0);
    if (argc > 2)
        rng_state = strtoull(argv[2], 0, 0) | 1;
    if (argc > 3)
        max_iter = strtoull(argv[3], 0, 0);
    if (!(secs > 0) || secs > 3600)
        secs = 10;
    signal(SIGPIPE, SIG_IGN); // echo writes race flow teardown by design
    frame = ram + FRAME;
    cpu.ram = ram, cpu.ramsize = sizeof ram;
    pci[4] = 6;
    net_test_addr = PEERIP;
    server_init();
    net_init(&cpu, pci, 20);
    fprintf(stderr, "net fuzz: %.1fs seed=%llu host=%s\n", secs, (unsigned long long)rng_state,
            pair_mode ? "socketpairs" : "loopback listeners");
    pc_lock();
    epoch_start();
    u64 deadline = host_ns() + (u64)(secs * 1000000000.0);
    int iter = 0;
    alarm((unsigned)(secs + 30));
    while (host_ns() < deadline) {
        iter++;
        if (max_iter && (u64)iter > max_iter)
            break;
        if (iter % 2048 == 0)
            epoch_start();
        int r = rndn(100);
        int kind = r < 30 ? K_TCP : r < 50 ? K_UDP : r < 60 ? K_ICMP : r < 70 ? K_DHCP
                   : r < 80 ? K_DNS : r < 88 ? K_ARP : r < 95 ? K_FRAG : K_RAW;
        fuzz_kind = kind;
        if (kind == K_FRAG)
            gen_fragments();
        else {
            int len = build_kind(kind);
            len = mutate(len, kind);
            sanitize(len);
            inject(len, kind);
        }
        drain_rx();
        if (iter % 256 == 0)
            service(1);
        if (iter % 20000 == 0)
            fprintf(stderr, "net fuzz: %d iterations, kind %d\n", iter, fuzz_kind);
        if (iter % 64 == 0 && host_ns() >= deadline)
            break;
    }
    net_reset();
    if (echo_started) {
        __atomic_store_n(&echo_stop, 1, __ATOMIC_RELEASE);
        pc_unlock();
        pthread_join(echo_thr, 0);
        echo_started = 0;
        pc_lock();
    }
    pc_unlock();
    net_stop();
    if (tcp_listen >= 0)
        close(tcp_listen);
    if (udp_srv >= 0)
        close(udp_srv);
    int *pairs[] = {tcp_pair, udp_pair, dns_pair};
    for (unsigned i = 0; i < sizeof pairs / sizeof *pairs; i++) {
        if (pairs[i][0] >= 0 && fcntl(pairs[i][0], F_GETFD) >= 0)
            close(pairs[i][0]);
        if (pairs[i][1] >= 0)
            close(pairs[i][1]);
    }
    printf("net fuzz: %d iterations survived (%s, %d epochs, %d tx frames, %d rx frames)\n", iter,
           pair_mode ? "socketpairs" : "loopback", epochs, out_frames, rx_frames);
    return iter > 100 ? 0 : 1;
}
