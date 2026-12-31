// SPDX-License-Identifier: GPL-3.0-only
// make build/check_net && build/check_net. A fake core and a pair of local echo servers.
#include "../src/net.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <ifaddrs.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { RX = 0x2800, TX = 0x3800, NR = 128, GUEST = 0x0a00020f, GW = 0x0a000202, PEER = 0xc0000201,
       FWD_TCP_GUEST = 9010, FWD_UDP_GUEST = 9011 };
static int fwd_tcp, fwd_udp;
static int connect_pair = -1, udp_pair = -1;
static u8 ram[1 << 20], pci[256], *frame = ram + 0x4000;
static CPU cpu = {.ram = ram, .ramsize = sizeof ram};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int irq, messages, vector, ext, kicked;
static u32 rx, tx;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void pc_lock(void) { pthread_mutex_lock(&lock); }
void pc_unlock(void) { pthread_mutex_unlock(&lock); }
void pc_kick(void) { kicked = 1, pthread_cond_signal(&cond); }
void pc_irq(int n, int level) { assert(n == 20); irq = level; }
void pc_msi(u64 a, u32 v) { assert(a == 0xfee00000); messages++, vector = v; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
static u32 rd(int r) { u32 v; net_mmio(0, r, &v, 4, 0); return v; }
static void wr(int r, u32 v) { net_mmio(0, r, &v, 4, 1); }
static u16 word(const u8 *p) { return p[0] << 8 | p[1]; }
static u32 dword(const u8 *p) { return (u32)word(p) << 16 | word(p + 2); }
static void w(u8 *p, u16 v) { p[0] = v >> 8, p[1] = v; }
static void d(u8 *p, u32 v) { w(p, v >> 16), w(p + 2, v); }
static u16 checksum(const u8 *p, int n, u32 s) {
    for (int i = 0; i < n; i++)
        s += p[i] << (i & 1 ? 0 : 8);
    while (s > 65535)
        s = (s >> 16) + (s & 65535);
    return ~s;
}
static u8 cap[8][1600];
static int caplen[8], capn, capon;
void net_test_output(const u8 *b, int n) {
    if (capon && capn < 8)
        memcpy(cap[capn], b, n < 1600 ? n : 1600), caplen[capn++] = n;
    if (word(b + 12) != 0x800)
        return;
    assert(!checksum(b + 14, 20, 0) && n == word(b + 16) + 14);
    if (word(b + 20) & 0x3fff)
        return;
    if (b[23] == 6 || (b[23] == 17 && word(b + 40)))
        assert(!checksum(b + 26, n - 26, b[23] + n - 34));
    if (b[23] == 1)
        assert(!checksum(b + 34, n - 34, 0));
}
static void wait_poll(void) {
    struct timespec t = {1, 0};
    if (!kicked)
        assert(!pthread_cond_timedwait_relative_np(&cond, &lock, &t));
    kicked = 0, net_poll();
}
static void rings(void) {
    wr(0, 1 << 26);
    for (u32 i = 0; i < NR; i++)
        *(u64 *)(ram + 0x1000 + i * 16) = 0x20000 + i * 2048;
    wr(RX, 0x1000), wr(RX + 8, NR * 16), wr(RX + 24, NR - 1), wr(0x100, 0x4008002);
    wr(TX, 0x2000), wr(TX + 8, 128), wr(0x400, 2);
}
static void setup(void) {
    wr(0, 1 << 26);
    assert(!(rd(0) & 1 << 26) && (rd(8) & 0xc3) == 0x83);
    int sum = 0;
    for (int i = 0; i < 64; i++) {
        wr(0x14, 4 * i + 1);
        assert(rd(0x14) & 2);
        sum += rd(0x14) >> 16;
    }
    assert((u16)sum == 0xbaba);
    wr(16, 66);
    int byte = 0;
    for (int i = 31; i >= 0; i--) {
        int v = 64 | ((0x03000000 >> i & 1) << 2);
        wr(16, v), wr(16, v + 1);
        byte = byte * 2 + (rd(16) >> 3 & 1);
    }
    assert(byte == 2);
    wr(16, 0);
    // 82574 BM PHY identity via MDIC, including ready and error bits.
    wr(0x20, 0x08220000);
    assert((rd(0x20) & 0x5000ffff) == 0x10000141);
    wr(0x20, 0x08230000);
    assert((rd(0x20) & 0x5000fff0) == 0x10000cb0);
    wr(0x20, 0x8210000);
    assert((rd(0x20) & 0x50000024) == 0x10000024);
    wr(0xc8, 4), wr(0xd0, 4);
    assert(irq && (rd(0xc0) & 0x80000004) == 0x80000004 && !irq);
    pci[0x82] = 0x81, *(u32 *)(pci + 0x84) = 0xfee00000, pci[0x8c] = 70;
    net_config();
    wr(0xc4, 60000), wr(0xc8, 4), rd(0xc0), wr(0xc8, 4);
    assert(messages == 1 && vector == 70);
    while (messages == 1)
        wait_poll();
    rd(0xc0);
    pci[0xa3] = 128, net_config();
    u32 table[] = {0xfee00000, 0, 71, 1}, pba;
    net_mmio(3, 16, table, 16, 1);
    wr(0xe4, 9), wr(0xdc, 1 << 20), wr(0xd0, 1 << 20), wr(0xc8, 1 << 20);
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(pba == 2 && messages == 2);
    net_mmio(3, 28, &(u32){0}, 4, 1);
    assert(messages == 3 && vector == 71 && !(rd(0xd0) & 1 << 20));
    pci[0xa3] = pci[0x82] = 0, net_config();
    rings();
}
static void post(u64 addr, u32 cmd, u32 opts) {
    u32 *desc = (void *)(ram + 0x2000 + tx * 16);
    memcpy(desc, &addr, 8), desc[2] = cmd, desc[3] = opts;
    tx = (tx + 1) % 8, wr(TX + 24, tx);
    assert(rd(TX + 16) == tx && (!(cmd & 1 << 27) || (desc[3] & 1)));
}
static void send_frame(int n) { post(0x4000, 0x0b000000 | n, 0); }
static u8 *next(void) {
    while (rd(RX + 16) == rx)
        wait_poll();
    u32 *r = (void *)(ram + 0x1000 + rx * 16);
    u8 *b = ram + 0x20000 + rx * 2048;
    int n = r[ext ? 3 : 2] & 65535;
    assert((r[ext ? 2 : 3] & 3) == 3 && n >= 60 && n <= 1514);
    if (word(b + 12) == 0x800) {
        int len = word(b + 16);
        assert(len <= n - 14 && !checksum(b + 14, 20, 0));
        if (b[23] == 6 || b[23] == 17)
            assert(!checksum(b + 26, len - 12, b[23] + len - 20));
    } else if (word(b + 12) == 0x86dd) {
        assert(n >= 54 && (b[14] >> 4) == 6);
        int plen = word(b + 18), nh = b[20];
        assert(plen <= n - 54);
        if (nh == 6 || nh == 17 || nh == 58) {
            u32 ps = (u32)(plen >> 16) + (u32)(plen & 65535) + (u32)nh;
            assert(!checksum(b + 22, 32 + plen, ps));
        }
    }
    *(u64 *)r = b - ram, r[2] = r[3] = 0;
    wr(RX + 24, rx), rx = (rx + 1) % NR;
    return b;
}
static u8 *packet(int proto, u32 ip, int n) {
    memset(frame, 0, 34 + n);
    memcpy(frame, "\2SF\0\0\2\2SF\0\0\1", 12);
    w(frame + 12, 0x800), frame[14] = 0x45, w(frame + 16, 20 + n);
    frame[22] = 64, frame[23] = proto, d(frame + 26, GUEST), d(frame + 30, ip);
    w(frame + 24, checksum(frame + 14, 20, 0));
    return frame + 34;
}
static void local(void) {
    packet(0, 0, 8);
    w(frame + 12, 0x806), d(frame + 14, 0x10800), d(frame + 18, 0x6040001);
    memcpy(frame + 22, frame + 6, 6), d(frame + 28, GUEST), d(frame + 38, GW);
    post(sizeof ram - 8, 0x0b00002a, 0);
    assert(!rd(RX + 16) && !rd(0x4080));
    wr(0x5404, 0), send_frame(42);
    assert(!rd(RX + 16));
    wr(0x5404, 0x80000100), send_frame(42);
    u8 *b = next();
    assert(word(b + 20) == 2 && dword(b + 28) == GW);
    assert(rd(0x4074) == 1 && !rd(0x4074));
    ext = 1, wr(0x5008, 0x8000);
    u8 *p = packet(17, ~0u, 252);
    w(p, 68), w(p + 2, 67), w(p + 4, 252);
    p += 8, p[0] = p[1] = 1, p[2] = 6, d(p + 4, 12345), d(p + 236, 0x63825363);
    for (int i = 1; i <= 3; i += 2) {
        p[240] = 53, p[241] = 1, p[242] = i, p[243] = 255;
        send_frame(286);
        b = next() + 42;
        assert(b[242] == (i == 1 ? 2 : 5) && dword(b + 16) == GUEST && dword(b + 4) == 12345);
        assert(dword(b + 257) == GW && dword(b + 263) == GW + 1);
    }
    p = packet(1, GW, 8), p[0] = 8, w(p + 4, 4321);
    post(0x4000, 0x0f24002a, 34 << 8);
    b = next() + 34;
    assert(!word(b) && word(b + 4) == 4321 && !checksum(b, 8, 0));
    u32 *q = (void *)(ram + 0x3000);
    *q = 0x80000;
    wr(0x2900, 0x3000), wr(0x2908, 128), wr(0x2918, 7);
    wr(0x5000, 0x2300), wr(0x5818, 0x20001), wr(0x5c00, 128);
    post(0x4000, 0x0f24002a, 34 << 8);
    assert(rd(0x2910) == 1 && q[0] == 0x102 && (q[2] & 3) == 3);
    wr(0x5818, 0);
    for (int i = 1; i >= 0; i--) {
        p = packet(1, GW, i ? 103 : 1480);
        if (!i)
            p[0] = 8, w(p + 4, 99);
        else
            p[102] = 42;
        w(frame + 20, i ? 185 : 0x2000), w(frame + 24, 0);
        w(frame + 24, checksum(frame + 14, 20, 0));
        send_frame(i ? 137 : 1514);
    }
    b = next();
    assert(word(b + 20) == 0x2000 && word(b + 38) == 99);
    b = next();
    assert(word(b + 20) == 185 && b[136] == 42);
}
static int server(int type, int *port) {
    int fd = socket(AF_INET, type, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof a;
    if (bind(fd, (void *)&a, len)) {
        assert(errno == EPERM || errno == EACCES);
        close(fd);
        int pair[2];
        assert(!socketpair(AF_UNIX, type, 0, pair));
        if (type == SOCK_STREAM)
            net_test_tcp = pair[0], *port = 2345;
        else
            net_test_udp = pair[0], *port = 3456;
        return pair[1];
    }
    assert(!getsockname(fd, (void *)&a, &len));
    *port = ntohs(a.sin_port);
    if (type == SOCK_STREAM)
        assert(!listen(fd, 2));
    return fd;
}
static int stream, dg, sport, dport;
static void *echo(void *arg) {
    (void)arg;
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    u8 buf[8192];
    int n = recvfrom(dg, buf, sizeof buf, 0, (void *)&a, &len);
    assert(n == 7 && !memcmp(buf, "datagram", 7));
    assert((net_test_udp < 0 ? sendto(dg, buf, n, 0, (void *)&a, len) : write(dg, buf, n)) == n);
    int fd = net_test_tcp < 0 ? accept(stream, 0, 0) : dup(stream);
    if (net_test_tcp >= 0)
        close(stream), stream = -1;
    assert(fd >= 0);
    while ((n = read(fd, buf, sizeof buf)) > 0)
        assert(write(fd, buf, n) == n);
    assert(!n && write(fd, "end", 3) == 3);
    close(fd);
    return 0;
}
static void dns(void) {
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    net_test_dns = pair[0];
    u8 *p = packet(17, GW + 1, 25);
    w(p, 1239), w(p + 2, 53), w(p + 4, 25), w(p + 8, 0x4321), w(p + 12, 1), w(p + 21, 1), w(p + 23, 1);
    send_frame(59);
    u8 reply[17];
    assert(read(pair[1], reply, 17) == 17 && !memcmp(reply, p + 8, 17));
    reply[2] = 0x81, reply[3] = 0x80;
    assert(write(pair[1], reply, 17) == 17);
    u8 *b = next();
    assert(dword(b + 26) == GW + 1 && word(b + 34) == 53 && word(b + 36) == 1239 && !memcmp(b + 42, reply, 17));
    close(pair[1]);
}
void net_test_dns_list(int n);
int net_test_dns_cur(void);
void net_test_dns_age(u64 ns);
static void dns_query(int pair1, u16 sport, u16 id) {
    u8 *p = packet(17, GW + 1, 25);
    w(p, sport), w(p + 2, 53), w(p + 4, 25), w(p + 8, id), w(p + 12, 1), w(p + 21, 1), w(p + 23, 1);
    send_frame(59);
    u8 q[17];
    assert(read(pair1, q, 17) == 17);
}
// A server that leaves a query unanswered for 2 s gives way to the Mac's next one; an answered one stays, and the
// flows left behind by a server that was given up do not count against the next (no flapping).
static void dns_failover(void) {
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    net_test_dns = pair[0]; // every DNS flow gets a dup of this socket: a reply goes to whichever reads first
    net_test_dns_list(2);
    dns_query(pair[1], 1300, 0x1111); // the only flow on this socket so far: the reply is its own
    u8 r[17] = {0x11, 0x11, 0x81, 0x80};
    assert(write(pair[1], r, 17) == 17);
    next();
    net_test_dns_age(3000000000ull);
    dns_query(pair[1], 1301, 0x2222); // the old query was answered: no change
    assert(net_test_dns_cur() == 0);
    dns_query(pair[1], 1302, 0x3333); // 1301 is not 2 s old yet: no change
    assert(net_test_dns_cur() == 0);
    net_test_dns_age(3000000000ull);
    dns_query(pair[1], 1303, 0x4444); // the first server left queries unanswered for 3 s
    assert(net_test_dns_cur() == 1);
    dns_query(pair[1], 1304, 0x5555); // the old server's flows no longer count: no flapping
    assert(net_test_dns_cur() == 1);
    net_test_dns_age(3000000000ull);
    dns_query(pair[1], 1305, 0x6666); // now the second server left queries unanswered: back to the first
    assert(net_test_dns_cur() == 0);
    close(pair[1]);
    net_test_dns = -1;
    net_test_dns_list(1);
}
// More conversations than there are slots: each one still gets its answer, and open TCP connections keep theirs.
int net_test_count(int proto);
static void flood_tcp(u16 from, int to, u32 seq, u32 ack, int flags) {
    u8 *p = packet(6, PEER, 20);
    w(p, from), w(p + 2, to), d(p + 4, seq), d(p + 8, ack), p[12] = 0x50, p[13] = flags, w(p + 14, 65535);
    w(p + 16, checksum(frame + 26, 28, 26));
    send_frame(54);
}
static void flood(void) {
    if (net_test_udp >= 0 || net_test_tcp >= 0)
        return; // the socket-pair fallback shares one socket between all flows
    int up, tp, u = server(SOCK_DGRAM, &up), t = server(SOCK_STREAM, &tp), before = net_test_count(6);
    struct timeval tv = {1, 0};
    assert(!setsockopt(u, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv));
    flood_tcp(1400, tp, 1000, 0, 2);
    u8 *b = next();
    assert(b[23] == 6 && word(b + 36) == 1400 && (b[47] & 0x12) == 0x12);
    u32 ack = dword(b + 38) + 1;
    flood_tcp(1400, tp, 1001, ack, 16);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    net_test_dns = pair[0], net_test_dns_list(2);
    dns_query(pair[1], 1401, 0x7777); // never answered, and its flow has to make room below
    for (int k = 0; k < 600; k++) {
        u8 *p = packet(17, PEER, 12), m[8];
        w(p, 20000 + k), w(p + 2, up), w(p + 4, 12), d(p + 8, k);
        send_frame(46);
        struct sockaddr_in a;
        socklen_t len = sizeof a;
        if (recvfrom(u, m, sizeof m, 0, (void *)&a, &len) != 4 || dword(m) != (u32)k) {
            printf("flood: datagram %d never left\n", k);
            exit(1);
        }
        assert(sendto(u, m, 4, 0, (void *)&a, len) == 4);
        b = next();
        assert(b[23] == 17 && word(b + 34) == up && word(b + 36) == 20000 + k && dword(b + 42) == (u32)k);
    }
    assert(net_test_count(6) == before + 1 && net_test_count(17) > 200);
    net_test_dns_age(3000000000ull);
    dns_query(pair[1], 1402, 0x7878); // the next server takes over all the same
    assert(net_test_dns_cur() == 1);
    close(pair[1]), net_test_dns = -1, net_test_dns_list(1);
    flood_tcp(1400, tp, 1001, ack, 4);
    assert(net_test_count(6) == before);
    close(u), close(t);
}
// Many short connections, one after another: the finished ones make room, open ones and their data stay.
static void short_tcp(void) {
    if (net_test_tcp >= 0)
        return;
    int tp, t = server(SOCK_STREAM, &tp);
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup(); // without flood()'s flows
    flood_tcp(1500, tp, 1000, 0, 2); // stays open
    u8 *b = next();
    assert(word(b + 36) == 1500 && (b[47] & 0x12) == 0x12);
    u32 open = dword(b + 38) + 1;
    flood_tcp(1500, tp, 1001, open, 16);
    int kept = accept(t, 0, 0);
    assert(kept >= 0);
    for (int k = 0; k < 600; k++) {
        flood_tcp(30000 + k, tp, 1000, 0, 2);
        b = next();
        if (word(b + 36) != 30000 + k || (b[47] & 0x3f) != 0x12) {
            printf("short_tcp: connection %d refused\n", k);
            exit(1);
        }
        u32 una = dword(b + 38) + 1;
        flood_tcp(30000 + k, tp, 1001, una, 16);
        int c = accept(t, 0, 0);
        assert(c >= 0 && !close(c));
        do
            b = next();
        while (!(b[47] & 1));
        assert(word(b + 36) == 30000 + k && dword(b + 38) == una);
        flood_tcp(30000 + k, tp, 1001, una + 1, 17);
        b = next();
        assert(word(b + 36) == 30000 + k && dword(b + 42) == 1002);
    }
    assert(net_test_count(6) > 200);
    assert(write(kept, "open", 4) == 4);
    do
        b = next();
    while (word(b + 36) != 1500 || word(b + 16) != 44);
    assert(dword(b + 38) == open && !memcmp(b + 54, "open", 4));
    close(kept), close(t);
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
}
static void datagrams(void) {
    u8 *p = packet(17, GW, 15);
    w(p, 1234), w(p + 2, dport), w(p + 4, 15), memcpy(p + 8, "blocked", 7);
    send_frame(49);
    p = packet(17, PEER, 15);
    w(p, 1234), w(p + 2, dport), w(p + 4, 15), memcpy(p + 8, "datagram", 7);
    w(frame + 24, 0), w(p + 6, ~checksum(frame + 26, 8, 17 + 15));
    post(0x000028220021180eull, 0x20000000, 0);
    post(0x4000, 0x2b100031, 0x300);
    u8 *b = next();
    assert(dword(b + 26) == PEER && word(b + 34) == dport && !memcmp(b + 42, "datagram", 7));
}
static u32 seq = 0xfffffff0, ack;
static void tcp(u32 ip, int flags, int win, int len) {
    int h = flags == 2 ? 28 : 20;
    u8 *p = packet(6, ip, h + len);
    w(p, 40000), w(p + 2, sport), d(p + 4, seq), d(p + 8, ack);
    p[12] = h << 2, p[13] = flags, w(p + 14, win);
    if (flags == 2)
        d(p + 20, 0x020405b4), d(p + 24, 0x01030302);
    for (int i = 0; i < len; i++)
        p[h + i] = i;
    if (len > 1460) {
        post(0x000032220021180eull, 0x2f000000 | len, 1460 << 16 | 54 << 8);
        post(0x4000, 0x24100000 | 100, 0x300);
        post(0x4000 + 100, 0x2f100000 | (len - 46), 0x300);
    } else {
        w(p + 16, checksum(frame + 26, 8 + h + len, 6 + h + len));
        send_frame(34 + h + len);
    }
}
static u8 *payload(void) {
    u8 *t;
    do {
        t = next() + 34;
    } while (t[13] == 16 && word(t - 18) == 40);
    return t;
}
static u64 nst[NS_NSTAT];
static void nsnap(void) { memcpy(nst, net_stats, sizeof nst); }
static u64 ndelta(int k) { return net_stats[k] - nst[k]; }
static void connection(void) {
    tcp(0x7f000001, 2, 1000, 0);
    assert(next()[47] == 0x14);
    tcp(GW, 2, 1000, 0);
    assert(next()[47] == 0x14);
    tcp(PEER, 2, 1000, 0);
    u8 *t = next() + 34;
    assert(t[13] == 18 && dword(t + 8) == seq + 1 && t[27] == 4 && dword(t + 20) == 0x020405b4u);
    ack = dword(t + 4) + 1, seq++;
    u32 ack0 = ack; // una when the ring start was 0
    tcp(PEER, 16, 0, 0);
    int total = 32000;
    tcp(PEER, 24, 0, total);
    seq += total;
    assert(rd(0x40f8) == 1);
    do {
        t = next() + 34;
        assert(t[13] == 16 && word(t - 18) == 40);
    } while (dword(t + 8) != seq);
    tcp(PEER, 16, 3, 0);
    for (int i = 0; i < 2; i++) { // withhold the first ACK
        t = payload();
        assert(dword(t + 4) == ack && word(t - 18) == 52 && t[31] == 11);
    }
    ack += 12;
    for (int done = 12; done < total;) {
        tcp(PEER, 16, 65535, 0);
        t = payload();
        int n = word(t - 18) - 40;
        assert(n > 0 && n <= 1460 && dword(t + 4) == ack);
        for (int i = 0; i < n; i++)
            assert(t[20 + i] == (u8)(done + i));
        done += n, ack += n;
    }
    for (int pass = 0; pass < 32; pass++) {
        tcp(PEER, 24, 65535, 32768), seq += 32768;
        for (int done = 0; done < 32768;) {
            t = payload();
            int n = word(t - 18) - 40;
            assert(n > 0 && n <= 1460 && dword(t + 4) == ack);
            for (int i = 0; i < n; i++)
                assert(t[20 + i] == (u8)(done + i));
            done += n, ack += n;
            tcp(PEER, 16, 65535, 0);
        }
    }
    // Fast retransmit: withhold the ACK, then 3 duplicate ACKs must bring the oldest
    // segment back at once, not after net.c's 200 ms retry timer.
    u32 una0 = ack;
    tcp(PEER, 24, 65535, 6000), seq += 6000;
    t = payload();
    int firstlen = word(t - 18) - 40;
    assert(dword(t + 4) == una0 && firstlen > 0 && firstlen <= 1460);
    for (int i = 0; i < firstlen; i++)
        assert(t[20 + i] == (u8)i);
    for (u32 off = una0 + (u32)firstlen; off < una0 + 6000;) {
        t = payload();
        int n = word(t - 18) - 40;
        assert(n > 0 && n <= 1460 && dword(t + 4) == off);
        off += (u32)n;
    }
    u64 t0 = host_ns();
    nsnap();
    for (int i = 0; i < 3; i++)
        tcp(PEER, 16, 65535, 0);
    t = payload();
    assert(host_ns() - t0 < 100000000ull);
    assert(ndelta(NS_DUPACK) == 3 && ndelta(NS_FASTREXMIT) == 1);
    assert(dword(t + 4) == una0 && word(t - 18) - 40 >= firstlen);
    for (int i = 0; i < firstlen; i++)
        assert(t[20 + i] == (u8)i);
    // at most once per loss episode: the next 3 duplicate ACKs must not refire
    nsnap();
    u32 head = rd(RX + 16);
    for (int i = 0; i < 3; i++)
        tcp(PEER, 16, 65535, 0);
    assert(rd(RX + 16) == head && ndelta(NS_DUPACK) == 3 && !ndelta(NS_FASTREXMIT));
    ack = una0 + 6000;
    tcp(PEER, 16, 65535, 0);
    // window updates (ack == una, window changed) are not duplicate ACKs
    una0 = ack;
    tcp(PEER, 24, 65535, 3000), seq += 3000;
    for (u32 off = una0; off < una0 + 3000;) {
        t = payload();
        int n = word(t - 18) - 40;
        assert(n > 0 && n <= 1460 && dword(t + 4) == off);
        off += (u32)n;
    }
    nsnap();
    head = rd(RX + 16);
    tcp(PEER, 16, 65534, 0), tcp(PEER, 16, 65533, 0), tcp(PEER, 16, 65532, 0);
    assert(rd(RX + 16) == head && !ndelta(NS_DUPACK) && !ndelta(NS_FASTREXMIT));
    ack = una0 + 3000;
    tcp(PEER, 16, 65535, 0);
    // ack until the ring start is 1000 bytes before the CAP wrap, then lose a segment there
    {
        u32 ring = (ack - ack0) % (1 << 20), target = (1 << 20) - 1000;
        u32 need = ring <= target ? target - ring : target + (1 << 20) - ring;
        for (u32 all = 0; all < need;) {
            int chunk = need - all < 32768 ? (int)(need - all) : 32768;
            tcp(PEER, 24, 65535, chunk), seq += (u32)chunk;
            for (int done = 0; done < chunk;) {
                t = payload();
                int n = word(t - 18) - 40;
                assert(n > 0 && n <= 1460);
                for (int i = 0; i < n; i++)
                    assert(t[20 + i] == (u8)(done + i));
                done += n;
            }
            ack += (u32)chunk, tcp(PEER, 16, 65535, 0), all += (u32)chunk;
        }
    }
    // at the wrap: retry() resends a full segment across it, resets dup, then 3 fresh dups fast-retransmit a full segment across it
    una0 = ack;
    tcp(PEER, 24, 65535, 6000), seq += 6000;
    for (u32 off = una0; off < una0 + 6000;) {
        t = payload();
        int n = word(t - 18) - 40;
        assert(n > 0 && n <= 1460 && dword(t + 4) == off);
        for (int i = 0; i < n; i++)
            assert(t[20 + i] == (u8)(off - una0 + (u32)i));
        off += (u32)n;
    }
    nsnap();
    tcp(PEER, 16, 65535, 0), tcp(PEER, 16, 65535, 0);
    assert(!ndelta(NS_FASTREXMIT));
    t = payload(); // the retry timer's resend of the segment at una
    assert(ndelta(NS_RETRY_FIRE) >= 1 && ndelta(NS_RETRY_RESEND) >= 1);
    assert(dword(t + 4) == una0 && word(t - 18) - 40 == 1460);
    for (int i = 0; i < 1460; i++)
        assert(t[20 + i] == (u8)i);
    nsnap();
    head = rd(RX + 16);
    tcp(PEER, 16, 65535, 0);
    assert(rd(RX + 16) == head && ndelta(NS_DUPACK) == 1 && !ndelta(NS_FASTREXMIT));
    tcp(PEER, 16, 65535, 0), tcp(PEER, 16, 65535, 0);
    t = payload();
    assert(ndelta(NS_FASTREXMIT) == 1 && dword(t + 4) == una0 && word(t - 18) - 40 == 1460);
    for (int i = 0; i < 1460; i++)
        assert(t[20 + i] == (u8)i);
    ack = una0 + 6000;
    tcp(PEER, 16, 65535, 0);
    // a FIN (ack == una, dup == 2) is not a duplicate ACK; then the usual close
    una0 = ack;
    tcp(PEER, 24, 65535, 3000), seq += 3000;
    for (u32 off = una0; off < una0 + 3000;) {
        t = payload();
        int n = word(t - 18) - 40;
        assert(n > 0 && n <= 1460 && dword(t + 4) == off);
        off += (u32)n;
    }
    tcp(PEER, 16, 65535, 0), tcp(PEER, 16, 65535, 0);
    nsnap();
    tcp(PEER, 17, 65535, 0), seq++;
    assert(!ndelta(NS_DUPACK) && !ndelta(NS_FASTREXMIT));
    assert(dword(next() + 42) == seq);
    t = payload();
    assert(dword(t + 4) == una0 + 3000 && !memcmp(t + 20, "end", 3));
    ack = una0 + 3000 + 3, tcp(PEER, 16, 65535, 0);
    t = payload();
    assert(t[13] == 17 && dword(t + 4) == ack);
    ack++, tcp(PEER, 16, 65535, 0);
}

static int ebit(int bit) {
    u32 v = 64 | (bit << 2);
    wr(16, v), wr(16, v + 1);
    return rd(16) >> 3 & 1;
}
static void roundtrip(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp)
        tmp = "/tmp";
    char path[512];
    snprintf(path, sizeof path, "%s/check_net_snap_XXXXXX", tmp);
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    wr(0x20, (1u << 21) | (4u << 16) | (1u << 26) | 0x4567);
    wr(16, 0);
    for (int i = 31; i >= 29; i--)
        ebit(0x03000000u >> i & 1);
    u32 mta = 0xdeadbeef;
    net_mmio(0, 0x5200, &mta, 4, 1);
    wr(0x5408, 0x11223344), wr(0x540c, 0x80556677);
    wr(0xc4, 0x1234), wr(0xe8, 0x2345), wr(0xec, 0x3456);
    u32 tbl[4] = {0xfee00000, 0, 72, 1};
    net_mmio(3, 16, tbl, 16, 1);
    packet(0, 0, 8);
    w(frame + 12, 0x806), d(frame + 14, 0x10800), d(frame + 18, 0x6040001);
    memcpy(frame + 22, frame + 6, 6), d(frame + 28, GUEST), d(frame + 38, GW);
    post(0x4000, 0x0a000000 | 20, 0);
    wr(0xc0, ~0u), wr(0xd0, 4), wr(0xc8, 4);
    assert(irq);
    Snap *s = snap_create(path);
    assert(s);
    snap_clock = host_ns();
    net_save(s);
    assert(!snap_close(s));
    u32 icr0 = rd(0xc0), ims0 = rd(0xd0), itr0 = rd(0xc4), eitr0 = rd(0xe8), eitr1 = rd(0xec);
    u32 mta0 = rd(0x5200), ral8 = rd(0x5408), ral12 = rd(0x540c);
    u32 tbl0[4];
    net_mmio(3, 16, tbl0, 16, 0);
    wr(0x20, (1u << 27) | (1u << 21) | (4u << 16));
    assert((rd(0x20) & 0xffff) == 0x4567);
    u64 eb = 0;
    for (int i = 28; i >= 0; i--)
        eb = eb << 1 | ebit(0x03000000u >> i & 1);
    for (int i = 0; i < 11; i++)
        eb = eb << 1 | ebit(0);
    assert(((eb >> 11) & 0xff) == 2);
    u32 rxf = rd(0x4074), txf = rd(0x4080), rxlo = rd(0x4088), rxhi = rd(0x408c);
    net_reset();
    assert(!irq && !rd(0xc4));
    s = snap_open(path);
    assert(s);
    snap_clock = host_ns();
    net_load(s);
    snap_close(s);
    unlink(path);
    assert(irq && rd(0xc0) == icr0);
    assert(rd(0xd0) == ims0 && rd(0xc4) == itr0 && rd(0xe8) == eitr0 && rd(0xec) == eitr1);
    assert(rd(0x5200) == mta0 && rd(0x5408) == ral8 && rd(0x540c) == ral12);
    u32 tbl1[4];
    net_mmio(3, 16, tbl1, 16, 0);
    assert(!memcmp(tbl0, tbl1, sizeof tbl0));
    wr(0x20, (1u << 27) | (1u << 21) | (4u << 16));
    assert((rd(0x20) & 0xffff) == 0x4567);
    u64 eb2 = 0;
    for (int i = 28; i >= 0; i--)
        eb2 = eb2 << 1 | ebit(0x03000000u >> i & 1);
    for (int i = 0; i < 11; i++)
        eb2 = eb2 << 1 | ebit(0);
    assert(eb2 == eb);
    assert(rd(0x4074) == rxf && rd(0x4080) == txf && rd(0x4088) == rxlo && rd(0x408c) == rxhi);
    assert(rd(RX + 16) == rx && rd(TX + 16) == tx);
    u8 *b = next();
    assert(b[23] == 6 && (b[47] & 4));
    post(0x4014, 0x0b000000 | 22, 0);
    b = next();
    assert(word(b + 12) == 0x806 && word(b + 20) == 2 && dword(b + 28) == GW && dword(b + 38) == GUEST);
}

static void linkstate(void) {
    rx = tx = 0, messages = ext = irq = 0, net_reset(), setup();
    assert(net_link(-1) == 1 && (rd(8) & 2));
    // A DNS flow established while up: later host replies must be delivered only while up.
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    net_test_dns = pair[0];
    u8 *p = packet(17, GW + 1, 25);
    w(p, 1239), w(p + 2, 53), w(p + 4, 25), w(p + 8, 0x4321), w(p + 12, 1), w(p + 21, 1), w(p + 23, 1);
    send_frame(59);
    u8 reply[17], want[17];
    assert(read(pair[1], reply, sizeof reply) == 17 && !memcmp(reply, p + 8, 17));
    memcpy(want, p + 8, 17), want[2] = 0x81, want[3] = 0x80;
    assert(write(pair[1], want, sizeof want) == 17);
    u8 *b = next();
    assert(dword(b + 26) == GW + 1 && word(b + 34) == 53 && word(b + 36) == 1239 && !memcmp(b + 42, want, 17));
    // LSC is recorded while masked; the line asserts once IMS allows it.
    wr(0xc4, 0), wr(0xd8, ~0u), wr(0xc0, ~0u), wr(0xd0, 0x40);
    assert(net_link(0) == 0 && !(rd(8) & 2));
    wr(0x20, 0x08210000);
    assert(!(rd(0x20) & 4));
    assert((rd(0xc0) & 0x80000004) == 4 && !irq);
    wr(0xd0, 4);
    assert(irq && (rd(0xc0) & 0x80000004) == 0x80000004 && !irq);
    // While down, TX frames are dropped and host replies are not delivered.
    rd(0x4080);
    u32 rxh = rd(RX + 16);
    p = packet(17, GW + 1, 25);
    w(p, 1239), w(p + 2, 53), w(p + 4, 25), w(p + 8, 0x4321), w(p + 12, 1), w(p + 21, 1), w(p + 23, 1);
    send_frame(59);
    assert(!rd(0x4080) && rd(RX + 16) == rxh);
    assert(recv(pair[1], reply, sizeof reply, MSG_DONTWAIT) < 0 && errno == EAGAIN);
    assert(write(pair[1], want, sizeof want) == 17);
    wait_poll();
    assert(rd(RX + 16) == rxh && rx == rxh);
    // Back up: LU returns, LSC fires, and the flow delivers again.
    assert(net_link(1) == 1 && (rd(8) & 2));
    wr(0x20, 0x08210000);
    assert(rd(0x20) & 4);
    assert(irq && (rd(0xc0) & 0x80000004) == 0x80000004 && !irq);
    assert(write(pair[1], want, sizeof want) == 17);
    wait_poll();
    b = next();
    assert(dword(b + 26) == GW + 1 && word(b + 34) == 53 && word(b + 36) == 1239 && !memcmp(b + 42, want, 17));
    close(pair[1]);
    // The link state survives a suspend snapshot.
    wr(0xc0, ~0u);
    net_link(0);
    assert((rd(0xc0) & 0x80000004) == 0x80000004 && !irq);
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp)
        tmp = "/tmp";
    char path[512];
    snprintf(path, sizeof path, "%s/check_net_link_XXXXXX", tmp);
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(path);
    assert(s);
    snap_clock = host_ns();
    net_save(s);
    assert(!snap_close(s));
    assert(net_link(1) == 1);
    rd(0xc0);
    s = snap_open(path);
    assert(s);
    snap_clock = host_ns();
    net_load(s);
    assert(!snap_close(s));
    unlink(path);
    assert(net_link(-1) == 0 && !(rd(8) & 2) && !(rd(0xc0) & 4) && !irq);
    // Old snapshots have no net.link record: they load with the link up.
    snprintf(path, sizeof path, "%s/check_net_link_XXXXXX", tmp);
    fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    s = snap_create(path);
    assert(s);
    assert(!snap_close(s));
    s = snap_open(path);
    assert(s);
    snap_clock = host_ns();
    net_load(s);
    assert(!snap_close(s));
    unlink(path);
    assert(net_link(-1) == 1 && (rd(8) & 2) && !(rd(0xc0) & 4) && !irq);
}

typedef struct {
    u32 reg[NET_REGS / 4], index, table[5][4], pending, signaled, bits, spi;
    u16 ipid;
    int mode;
    u8 client[6];
} NetRegsState;
typedef struct {
    u8 ctx[16], frame[65536 + 256];
    int n, bad, opts, tso;
} NetTxState;
typedef struct { NetTxState tx[2]; } NetTxSnap;
typedef struct { u32 ip; u16 port, local; u32 rcv, seq; } NetRstRec;
typedef struct { u32 n; NetRstRec f[256]; } NetRstList;
static Snap *bad_snap(char *path) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp)
        tmp = "/tmp";
    snprintf(path, 1024, "%s/check_net_bad_XXXXXX", tmp);
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    Snap *s = snap_create(path);
    assert(s);
    return s;
}
static void load_snap(char *path) {
    Snap *s = snap_open(path);
    assert(s);
    snap_clock = host_ns();
    net_load(s);
    assert(!snap_close(s));
    unlink(path);
}
static void hostile(void) {
    NetRegsState nr;
    memset(&nr, 0, sizeof nr);
    nr.reg[(RX + 8) / 4] = 0x7f; // masks to zero: head and tail must clear
    nr.reg[(RX + 16) / 4] = ~0u;
    nr.reg[(RX + 24) / 4] = 0xdeadbeef;
    nr.reg[(RX + 256 + 8) / 4] = 0x80; // eight entries: fold heads/tails into them
    nr.reg[(RX + 256 + 16) / 4] = 0x12345;
    nr.reg[(RX + 256 + 24) / 4] = 0x54321;
    nr.reg[TX / 4] = 0x2000;
    nr.reg[(TX + 8) / 4] = 0x80;
    nr.reg[(TX + 16) / 4] = 8;
    nr.reg[(TX + 24) / 4] = 9;
    nr.reg[(TX + 256) / 4] = 0x2100;
    nr.reg[(TX + 256 + 8) / 4] = 0x80;
    nr.reg[(TX + 256 + 16) / 4] = 0x10000008;
    nr.reg[(TX + 256 + 24) / 4] = 0x10000009;
    nr.index = ~0u, nr.mode = 99;
    static NetTxSnap ntx;
    memset(&ntx, 0, sizeof ntx);
    ntx.tx[0].n = 0x40000000, ntx.tx[1].n = -7;
    memset(ram + 0x4000, 0, 64);
    for (int q = 0; q < 2; q++) {
        u32 *d = (u32 *)(ram + 0x2000 + q * 0x100);
        d[0] = 0x4000, d[1] = 0, d[2] = 0x0b000000 | 20, d[3] = 0;
    }
    char path[1024];
    Snap *s = bad_snap(path);
    snap_put(s, "net.regs", &nr, sizeof nr);
    snap_put(s, "net.tx", &ntx, sizeof ntx);
    assert(!snap_close(s));
    load_snap(path);
    assert(rd(RX + 8) == 0 && rd(RX + 16) == 0 && rd(RX + 24) == 0);
    assert(rd(RX + 256 + 8) == 0x80 && rd(RX + 256 + 16) == 5 && rd(RX + 256 + 24) == 1);
    assert(rd(TX + 16) == 0 && rd(TX + 24) == 1);
    assert(rd(TX + 256 + 16) == 0 && rd(TX + 256 + 24) == 1);
    assert(net_io(4, 0, 0) == ~0u);
    wr(0x400, 2); // both queues carry one descriptor; a wild saved frame length must not be used
    assert(rd(0x4080) == 2);
    // an oversized RST list is ignored; a one-entry list is flushed into a valid RX ring
    NetRstList rl;
    memset(&rl, 0, sizeof rl);
    rl.n = 257;
    for (int i = 0; i < 256; i++)
        rl.f[i] = (NetRstRec){.ip = 0x0a00020f, .port = 80, .local = 1234, .rcv = 1, .seq = 2};
    memset(&nr, 0, sizeof nr);
    nr.reg[(RX + 8) / 4] = 0x80;
    nr.reg[(RX + 24) / 4] = 1;
    nr.reg[RX / 4] = 0x1000;
    nr.reg[0x100 / 4] = 10;
    *(u64 *)(ram + 0x1000) = 0x8000;
    s = bad_snap(path);
    snap_put(s, "net.regs", &nr, sizeof nr);
    snap_put(s, "net.rst", &rl, sizeof rl);
    assert(!snap_close(s));
    load_snap(path);
    net_poll();
    assert(rd(RX + 16) == 0);
    rl.n = 1;
    s = bad_snap(path);
    snap_put(s, "net.regs", &nr, sizeof nr);
    snap_put(s, "net.rst", &rl, sizeof rl);
    assert(!snap_close(s));
    load_snap(path);
    net_poll();
    assert(rd(RX + 16) == 1);
}
static void webdav(void) {
    int old = sport;
    sport = 80;
    tcp(GW, 2, 1000, 0);
    u8 *t = next() + 34;
    assert(t[13] == 18);
    assert(dword(t + 20) == 0x020405b4u); // MSS 1460 for the 10.0.2.2:80 WebDAV flow
    assert(t[24] == 1 && t[25] == 3 && t[26] == 3 && t[27] == 4);
    assert(word(t + 14) == 65535); // 64 KiB field shifted by 4 = nearly 1 MiB receive window
    tcp(GW, 4, 0, 0);
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char dir[512];
    snprintf(dir, sizeof dir, "%ssfnet-XXXXXX", tmp);
    assert(mkdtemp(dir));
    setenv("SHARE", dir, 1);
    tcp(GW, 2, 1000, 0);
    t = next() + 34;
    assert(t[13] == 18);
    tcp(GW, 4, 0, 0);
    unsetenv("SHARE");
    tcp(GW, 2, 1000, 0);
    assert(next()[47] == 18);
    tcp(GW, 4, 0, 0);
    assert(!rmdir(dir));
    sport = old;
}

static u32 gtseq, gtack;
static void gtcp(int from, int to, int flags, const void *data, int len) {
    int h = 20;
    u8 *p = packet(6, GW, h + len);
    w(p, from), w(p + 2, to), d(p + 4, gtseq), d(p + 8, gtack);
    p[12] = h << 2, p[13] = flags, w(p + 14, 65535);
    if (len)
        memcpy(p + h, data, len);
    w(p + 16, 0), w(p + 16, checksum(frame + 26, 8 + h + len, 6 + h + len));
    send_frame(34 + h + len);
}
static void forwarded(void) {
    struct sockaddr_in a = {.sin_len = sizeof a, .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                            .sin_port = htons(fwd_tcp)};
    int fd;
    if (connect_pair >= 0) {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        assert(write(connect_pair, pair, sizeof(int)) == sizeof(int));
        fd = pair[1];
    } else {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        assert(fd >= 0 && !connect(fd, (void *)&a, sizeof a));
    }
    u8 *b = next(), *ip = b + 14, *t = b + 34;
    assert(ip[9] == 6 && dword(ip + 12) == GW && dword(ip + 16) == GUEST);
    int h = (t[12] >> 4) * 4, port = word(t), gport = word(t + 2);
    assert(h == 28 && gport == FWD_TCP_GUEST && t[13] == 2);
    u32 seq = dword(t + 4);
    gtseq = 0x10203040, gtack = seq + 1;
    gtcp(gport, port, 18, 0, 0), gtseq++;
    b = next(), t = b + 34, h = (t[12] >> 4) * 4;
    assert(word(t) == port && word(t + 2) == gport && t[13] == 16);
    assert(dword(t + 4) == seq + 1 && dword(t + 8) == gtseq);
    assert(write(fd, "ping", 4) == 4);
    t = payload(), h = (t[12] >> 4) * 4;
    int n = word(t - 18) - 20 - h;
    assert(dword(t + 4) == seq + 1 && dword(t + 8) == gtseq && n == 4 && !memcmp(t + h, "ping", 4));
    gtack = seq + 5;
    gtcp(gport, port, 16, 0, 0);
    gtcp(gport, port, 24, "pong", 4), gtseq += 4;
    u8 buf[16];
    assert(read(fd, buf, 4) == 4 && !memcmp(buf, "pong", 4));
    t = next() + 34;
    assert(t[13] == 16 && dword(t + 4) == seq + 5 && dword(t + 8) == gtseq);
    gtcp(gport, port, 17, 0, 0), gtseq++;
    assert(!read(fd, buf, sizeof buf));
    t = next() + 34;
    assert(t[13] == 16 && dword(t + 8) == gtseq);
    close(fd);
    t = next() + 34;
    assert(t[13] == 17 && dword(t + 4) == seq + 5 && dword(t + 8) == gtseq);
    gtack = seq + 6;
    gtcp(gport, port, 16, 0, 0);

    { // RFC 7323: window in SYN|ACK is unscaled even when Window Scale option is present
        int fd2;
        if (connect_pair >= 0) {
            int pair[2];
            assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
            assert(write(connect_pair, pair, sizeof(int)) == sizeof(int));
            fd2 = pair[1];
        } else {
            fd2 = socket(AF_INET, SOCK_STREAM, 0);
            assert(fd2 >= 0 && !connect(fd2, (void *)&a, sizeof a));
        }
        b = next(), t = b + 34;
        int port2 = word(t), gport2 = word(t + 2);
        assert(gport2 == FWD_TCP_GUEST && t[13] == 2);
        u32 seq2 = dword(t + 4);
        gtseq = 0x20304050, gtack = seq2 + 1;
        int sh = 24;
        u8 *sp = packet(6, GW, sh);
        w(sp, gport2), w(sp + 2, port2), d(sp + 4, gtseq), d(sp + 8, gtack);
        sp[12] = sh << 2, sp[13] = 18, w(sp + 14, 1000);
        sp[20] = 1, sp[21] = 3, sp[22] = 3, sp[23] = 8; // NOP + WSCALE=8
        w(sp + 16, 0), w(sp + 16, checksum(frame + 26, 8 + sh, 6 + sh));
        send_frame(34 + sh);
        gtseq++;
        b = next(), t = b + 34;
        assert(word(t) == port2 && word(t + 2) == gport2 && t[13] == 16);
        u8 big[4096];
        memset(big, 'A', sizeof big);
        assert(write(fd2, big, sizeof big) == (ssize_t)sizeof big);
        t = payload(), h = (t[12] >> 4) * 4;
        int n1 = word(t - 18) - 20 - h;
        assert(n1 == 1000);
        gtack = seq2 + 1 + n1;
        gtcp(gport2, port2, 16, 0, 0);
        int got = n1;
        while (got < (int)sizeof big) {
            t = payload(), h = (t[12] >> 4) * 4;
            got += word(t - 18) - 20 - h;
        }
        assert(got == (int)sizeof big);
        gtcp(gport2, port2, 4, 0, 0);
        close(fd2);
    }

    int us = udp_pair >= 0 ? udp_pair : socket(AF_INET, SOCK_DGRAM, 0);
    assert(us >= 0);
    a.sin_port = htons(fwd_udp);
    assert((udp_pair >= 0 ? write(us, "u1", 2) : sendto(us, "u1", 2, 0, (void *)&a, sizeof a)) == 2);
    b = next(), ip = b + 14;
    u8 *u = b + 34;
    assert(ip[9] == 17 && dword(ip + 12) == GW && dword(ip + 16) == GUEST);
    int usport = word(u), ugport = word(u + 2);
    assert(ugport == FWD_UDP_GUEST && word(u + 4) == 10 && !memcmp(u + 8, "u1", 2));
    u8 *p = packet(17, GW, 10);
    w(p, ugport), w(p + 2, usport), w(p + 4, 10), memcpy(p + 8, "u2", 2);
    w(p + 6, 0), w(p + 6, checksum(frame + 26, 18, 27));
    send_frame(44);
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    assert(recvfrom(us, buf, sizeof buf, 0, (void *)&from, &fl) == 2 && !memcmp(buf, "u2", 2));
    if (udp_pair < 0)
        assert(ntohs(from.sin_port) == fwd_udp && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    close(us);
}
/* ---- packet loss: a simulated guest TCP endpoint against net.c ----
 * Down (outside->guest): net.c is the sender. The guest drops every Nth
 * first-transmission data segment, buffers the rest out of order, dupACKs
 * each out-of-order segment, ACKs contiguous data, and re-ACKs rcv_nxt
 * once when delivery stops at a hole with buffered data beyond it.
 * Retransmissions (seq below the emitted high-water mark) are never
 * dropped, so the drop
 * pattern cannot alias onto its own retransmits; recovery of a hole near
 * the window or transfer tail, where fewer than 3 dupACKs are possible,
 * falls to net.c's retry timer.
 * Up (guest->outside): the guest is the sender in batches, net.c ACKs
 * gaps with dupACKs and forwards only in-order bytes, so after a hole the
 * guest retransmits from the hole (go-back-N): fast (3 dupACKs) or timeout.
 * The advertised guest window (40000<<2, about 109 segments) stays below
 * the 128-entry RX ring so fast retransmits are not masked by ring-full
 * drops in this harness. */
static u8 pat(u32 i) { return (u8)(i * 31u + (i >> 4) * 17u + 5u); }
typedef struct { int fd; u32 total, got, bad_at; int bad, done; } Host;
static void *sink_fn(void *a) {
    Host *h = a;
    u8 b[16384];
    int n;
    while ((n = read(h->fd, b, sizeof b)) > 0)
        for (int i = 0; i < n; i++, h->got++)
            if (b[i] != pat(h->got) && !h->bad)
                h->bad = 1, h->bad_at = h->got;
    shutdown(h->fd, SHUT_WR); // half-close so net.c sees host EOF and sends its FIN
    __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
    return 0;
}
static void *source_fn(void *a) {
    Host *h = a;
    u8 b[8192];
    u32 off = 0;
    while (off < h->total && !h->bad) {
        int n = (int)sizeof b < (int)(h->total - off) ? (int)sizeof b : (int)(h->total - off), w = 0;
        for (int i = 0; i < n; i++)
            b[i] = pat(off + i);
        while (w < n) {
            int k = write(h->fd, b + w, n - w);
            if (k < 0) {
                if (errno == EINTR)
                    continue;
                h->bad = 1, h->bad_at = off + w;
                break;
            }
            w += k;
        }
        off += n;
    }
    h->got = off;
    shutdown(h->fd, SHUT_WR);
    __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
    return 0;
}
typedef struct { int p0, p1, old; Host h; pthread_t th; } LHost;
static void lhost(LHost *c, int source, u32 total) {
    int pr[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pr));
    c->p0 = pr[0], c->p1 = pr[1], c->old = net_test_tcp, net_test_tcp = pr[0];
    c->h = (Host){.fd = pr[1], .total = total};
    assert(!pthread_create(&c->th, 0, source ? source_fn : sink_fn, &c->h));
}
static void lhost_wait(LHost *c) {
    u64 dl = host_ns() + 10000000000ull;
    while (!__atomic_load_n(&c->h.done, __ATOMIC_ACQUIRE) && host_ns() < dl)
        wait_poll();
    assert(__atomic_load_n(&c->h.done, __ATOMIC_ACQUIRE));
    pthread_join(c->th, 0);
    close(c->p0), close(c->p1);
    assert(!c->h.bad);
}
static void lsend(u16 lp, u16 rp, u32 sq, u32 ak, int flags, int win, const u8 *data, int len, int scale) {
    int h = flags == 2 ? 28 : 20;
    u8 *p = packet(6, PEER, h + len);
    w(p, lp), w(p + 2, rp), d(p + 4, sq), d(p + 8, ak), p[12] = h << 2, p[13] = (u8)flags, w(p + 14, (u16)win);
    if (flags == 2)
        d(p + 20, 0x020405b4), p[24] = 1, p[25] = 3, p[26] = 3, p[27] = (u8)scale;
    if (len)
        memcpy(p + h, data, len);
    w(p + 16, 0), w(p + 16, checksum(frame + 26, 8 + h + len, 6 + h + len));
    send_frame(34 + h + len);
}
typedef struct { u16 sp, dp; u32 sq, ak; int flags, win, plen; u8 data[1460]; } LFrame;
static LFrame lf;
static void recv_frame(u16 lp, u16 rp) {
    u8 *b = next(), *t = b + 34;
    int h = (t[12] >> 4) * 4;
    assert(word(b + 12) == 0x800 && b[23] == 6 && h >= 20);
    lf.sp = word(t), lf.dp = word(t + 2), lf.sq = dword(t + 4), lf.ak = dword(t + 8);
    lf.flags = t[13], lf.win = word(t + 14), lf.plen = word(b + 16) - 20 - h;
    assert(lf.sp == rp && lf.dp == lp && lf.plen >= 0 && lf.plen <= 1460);
    if (lf.plen)
        memcpy(lf.data, t + h, lf.plen);
}
static void await_frame(u16 lp, u16 rp) {
    u64 dl = host_ns() + 5000000000ull;
    while (rd(RX + 16) == rx && host_ns() < dl)
        wait_poll();
    assert(rd(RX + 16) != rx);
    recv_frame(lp, rp);
}
static void lshake(u16 lp, u16 rp, u32 g0, int synwin, int ackwin, int scale, u32 *gseq, u32 *pbase) {
    lsend(lp, rp, g0, 0, 2, synwin, 0, 0, scale);
    recv_frame(lp, rp);
    assert(lf.flags == 0x12 && lf.ak == g0 + 1);
    *pbase = lf.sq + 1, *gseq = g0 + 1;
    lsend(lp, rp, *gseq, *pbase, 16, ackwin, 0, 0, scale);
}
typedef struct { u32 wire, drops, probes, fin_drops, timeout, fast, dupack, persist, finretry; } LStats;
static LStats recv_all(u16 lp, u16 rp, u32 gseq, u32 pbase, u32 total, int dropn, int fin_drop, int probe, const char *name) {
    u8 *buf = malloc(total), *seen = calloc(total, 1);
    assert(buf && seen);
    LStats s = {0};
    u32 contig = 0, hi = 0, seen_end = 0;
    int finseen = 0, finacked = 0, reopened = !probe;
    u64 dl = host_ns() + 30000000000ull;
    nsnap();
    while (!finacked) {
        if (host_ns() > dl)
            fprintf(stderr, "%s: contig %u/%u wire %u drops %u probes %u\n", name, contig, total, s.wire, s.drops, s.probes), assert(0);
        recv_frame(lp, rp);
        if (lf.flags & 2) { // duplicate SYNACK: ACK it again
            lsend(lp, rp, gseq, lf.sq + 1, 16, probe && !reopened ? 0 : 40000, 0, 0, 2);
            continue;
        }
        if (!lf.plen && !(lf.flags & 1) && lf.flags == 16 && lf.sq == pbase + contig - 1 && lf.ak == gseq) {
            s.probes++; // persist probe: zero-length ACK at una-1
            if (probe && s.probes == 1)
                continue; // drop the first probe
            reopened = 1;
            u32 ak = pbase + contig + (finseen && contig == total);
            if (ak == pbase + total + 1)
                finacked = 1;
            lsend(lp, rp, gseq, ak, 16, 40000, 0, 0, 2);
            continue;
        }
        int drop = 0;
        u32 contig_before = contig;
        if (lf.plen) {
            u32 off = lf.sq - pbase;
            assert(off + (u32)lf.plen <= total);
            int rex = off < hi;
            if (off + (u32)lf.plen > hi)
                hi = off + (u32)lf.plen;
            if (!rex) {
                s.wire++;
                if (dropn && s.wire % (u32)dropn == 0)
                    drop = 1, s.drops++;
            }
            if (!drop) {
                memcpy(buf + off, lf.data, lf.plen);
                if (off + (u32)lf.plen > seen_end)
                    seen_end = off + (u32)lf.plen;
                for (int i = 0; i < lf.plen; i++)
                    seen[off + i] = 1;
                while (contig < total && seen[contig])
                    assert(buf[contig] == pat(contig)), contig++;
            }
        }
        if (lf.flags & 1) {
            assert(lf.sq == pbase + total && !lf.plen);
            if (fin_drop && !s.fin_drops)
                drop = 1, s.fin_drops = 1; // drop the first FIN
            else
                finseen = 1;
        }
        if (drop || !(lf.plen || (lf.flags & 1)))
            continue;
        u32 ak = pbase + contig + (finseen && contig == total);
        if (ak == pbase + total + 1)
            finacked = 1;
        lsend(lp, rp, gseq, ak, 16, probe && !reopened ? 0 : 40000, 0, 0, 2);
        // Delivery stopped at a hole with buffered data beyond it: ACK rcv_nxt
        // once more. This is the first dupACK for that hole (the ACK above
        // advanced una to it); the next out-of-order segments reach three.
        if (contig > contig_before && contig < total && !seen[contig] && seen_end > contig)
            lsend(lp, rp, gseq, ak, 16, probe && !reopened ? 0 : 40000, 0, 0, 2);
    }
    s.timeout = ndelta(NS_RETRY_FIRE), s.fast = ndelta(NS_FASTREXMIT), s.dupack = ndelta(NS_DUPACK);
    s.persist = ndelta(NS_RETRY_PERSIST), s.finretry = ndelta(NS_RETRY_FIN);
    printf("loss %s total=%u wire=%u drops=%u probes=%u findrops=%u fastrexmit=%llu timeout=%llu dupack=%llu persist=%llu finretry=%llu\n",
           name, total, s.wire, s.drops, s.probes, s.fin_drops, (unsigned long long)s.fast,
           (unsigned long long)s.timeout, (unsigned long long)s.dupack, (unsigned long long)s.persist,
           (unsigned long long)s.finretry);
    fflush(stdout);
    free(buf), free(seen);
    return s;
}
static void close_down(u16 lp, u16 rp, u32 gseq, u32 pbase, u32 total) {
    lsend(lp, rp, gseq, pbase + total + 1, 17, 40000, 0, 0, 2);
    u64 dl = host_ns() + 10000000000ull;
    for (;;) {
        if (host_ns() > dl)
            assert(0);
        recv_frame(lp, rp);
        if (lf.flags == 16 && lf.ak == gseq + 1 && !lf.plen)
            return;
        if (lf.flags & 1)
            lsend(lp, rp, gseq + 1, lf.sq + 1, 16, 40000, 0, 0, 2);
    }
}
static u32 drain_acks(u16 lp, u16 rp, u32 g0, u32 una, u32 *dup) {
    u32 rel = una, d = 0;
    net_poll();
    while (rd(RX + 16) != rx) {
        recv_frame(lp, rp);
        assert(!lf.plen && !(lf.flags & 3));
        u32 r = lf.ak - (g0 + 1);
        if (r > rel)
            rel = r, d = 0;
        else if (r == rel)
            d++;
        else
            assert(0);
    }
    *dup = d;
    return rel;
}
typedef struct { u32 drops, fast, rto, rexsegs, fin_drops; } UStats;
static UStats send_all(u16 lp, u16 rp, u32 g0, u32 pbase, u32 total, int dropn, int fin_drop, const char *name) {
    UStats s = {0};
    u8 seg[1460];
    u32 una = 0, done = 0, idx = 0, gseq = g0 + 1;
    u64 dl = host_ns() + 30000000000ull;
    nsnap();
    while (done < total) {
        if (host_ns() > dl)
            fprintf(stderr, "%s: stuck at %u/%u\n", name, una, total), assert(0);
        u32 bend = done + 32 * 1460 < total ? done + 32 * 1460 : total;
        for (u32 off = done; off < bend; off += 1460) {
            int len = bend - off < 1460 ? (int)(bend - off) : 1460;
            if (dropn && ++idx % (u32)dropn == 0) {
                s.drops++;
                continue; // segment lost on the wire
            }
            if (!dropn)
                idx++;
            for (int i = 0; i < len; i++)
                seg[i] = pat(off + i);
            lsend(lp, rp, gseq + off, pbase, 24, 65535, seg, len, 1);
        }
        u32 dup;
        una = drain_acks(lp, rp, g0, una, &dup);
        for (int pass = 0; una < bend; pass++) {
            assert(pass < 8);
            u32 before = una;
            if (!pass && dup >= 3)
                s.fast++;
            else
                s.rto++;
            for (u32 off = una; off < bend; off += 1460) {
                int len = bend - off < 1460 ? (int)(bend - off) : 1460;
                for (int i = 0; i < len; i++)
                    seg[i] = pat(off + i);
                s.rexsegs++;
                lsend(lp, rp, gseq + off, pbase, 24, 65535, seg, len, 1);
            }
            una = drain_acks(lp, rp, g0, una, &dup);
            if (una == before && una < bend)
                for (int i = 0; i < 25; i++) { // no progress: let the worker flush queued host data
                    pc_unlock(), usleep(1000), pc_lock(), net_poll();
                }
        }
        assert(una == bend);
        done = bend;
        for (int i = 0; i < 3; i++) { // yield so queued host data flushes between batches
            pc_unlock(), usleep(1000), pc_lock(), net_poll();
        }
    }
    u32 finseq = gseq + total;
    lsend(lp, rp, finseq, pbase, 17, 65535, 0, 0, 1);
    int finacked = 0, netfin = 0;
    while (!(finacked && netfin)) {
        if (host_ns() > dl)
            assert(0);
        recv_frame(lp, rp);
        if (lf.flags == 16 && lf.ak == finseq + 1 && !lf.plen) { // pure ACK only: net's FIN acks our FIN too, but is not the re-ACK
            if (fin_drop && !s.fin_drops) {
                s.fin_drops++; // drop net's ACK of our FIN, then resend the FIN so net must re-ACK it
                lsend(lp, rp, finseq, pbase, 17, 65535, 0, 0, 1);
            } else
                finacked = 1;
        }
        if ((lf.flags & 1) && !netfin) {
            assert(lf.sq == pbase && !lf.plen);
            lsend(lp, rp, finseq + 1, pbase + 1, 16, 65535, 0, 0, 1);
            netfin = 1;
        }
    }
    while (rd(RX + 16) != rx) // duplicate FINs already queued
        recv_frame(lp, rp);
    printf("loss %s total=%u drops=%u guest_fast=%u guest_rto=%u rexmit_segs=%u findrops=%u net_timeout=%llu net_fastrexmit=%llu\n",
           name, total, s.drops, s.fast, s.rto, s.rexsegs, s.fin_drops, (unsigned long long)ndelta(NS_RETRY_FIRE),
           (unsigned long long)ndelta(NS_FASTREXMIT));
    fflush(stdout);
    return s;
}
static void loss_down(int n) {
    char name[32];
    snprintf(name, sizeof name, "down%d", n);
    LHost c;
    lhost(&c, 1, 2 * 1024 * 1024);
    u32 gseq, pbase;
    lshake(43010 + n, 23600 + n, 0x51000000 + (u32)n * 0x10000, 40000, 40000, 2, &gseq, &pbase);
    net_test_tcp = c.old;
    LStats s = recv_all(43010 + n, 23600 + n, gseq, pbase, 2 * 1024 * 1024, n, 0, 0, name);
    assert(s.drops > 0 && s.fast * 2 >= s.drops && s.timeout <= 96);
    lhost_wait(&c);
    assert(c.h.got == 2 * 1024 * 1024);
    close_down(43010 + n, 23600 + n, gseq, pbase, 2 * 1024 * 1024);
}
static void loss_up(int n) {
    char name[32];
    snprintf(name, sizeof name, "up%d", n);
    LHost c;
    lhost(&c, 0, 2 * 1024 * 1024);
    u32 gseq, pbase, g0 = 0x61000000 + (u32)n * 0x10000;
    lshake(43020 + n, 23610 + n, g0, 65535, 65535, 2, &gseq, &pbase);
    net_test_tcp = c.old;
    UStats s = send_all(43020 + n, 23610 + n, g0, pbase, 2 * 1024 * 1024, n, 0, name);
    assert(s.drops > 0 && s.fast > 0 && s.rto <= 64);
    lhost_wait(&c);
    assert(c.h.got == 2 * 1024 * 1024);
}
static void loss_syn(void) {
    LHost c;
    lhost(&c, 1, 10000);
    u16 lp = 43031, rp = 23605;
    u32 g0 = 0x71000000;
    int synack_drops = 0;
    nsnap();
    lsend(lp, rp, g0, 0, 2, 40000, 0, 0, 2);
    recv_frame(lp, rp);
    assert((lf.flags & 0x12) == 0x12 && lf.ak == g0 + 1);
    u32 pbase = lf.sq + 1;
    synack_drops++; // drop the first SYNACK: send nothing, net's retry timer must resend it
    await_frame(lp, rp);
    assert((lf.flags & 0x12) == 0x12 && lf.ak == g0 + 1 && lf.sq + 1 == pbase);
    assert(ndelta(NS_RETRY_SYNACK) >= 1);
    synack_drops++; // drop the timer SYNACK too: a retransmitted SYN must get a fresh SYNACK, not the timer's
    nsnap();
    lsend(lp, rp, g0, 0, 2, 40000, 0, 0, 2);
    await_frame(lp, rp);
    assert((lf.flags & 0x12) == 0x12 && lf.ak == g0 + 1 && lf.sq + 1 == pbase);
    assert(!ndelta(NS_RETRY_SYNACK));
    assert(synack_drops == 2);
    lsend(lp, rp, g0 + 1, pbase, 16, 40000, 0, 0, 2);
    net_test_tcp = c.old;
    recv_all(lp, rp, g0 + 1, pbase, 10000, 0, 0, 0, "syndrop");
    lhost_wait(&c);
    close_down(lp, rp, g0 + 1, pbase, 10000);
    puts("loss SYNACK timer and duplicate-SYN drops recovered, data intact");
}
static void loss_findown(void) {
    LHost c;
    lhost(&c, 1, 20000);
    u32 gseq, pbase;
    lshake(43032, 23606, 0x72000000, 40000, 40000, 2, &gseq, &pbase);
    net_test_tcp = c.old;
    LStats s = recv_all(43032, 23606, gseq, pbase, 20000, 0, 1, 0, "findown");
    assert(s.fin_drops == 1 && s.finretry >= 1);
    lhost_wait(&c);
    close_down(43032, 23606, gseq, pbase, 20000);
}
static void loss_finup(void) {
    LHost c;
    lhost(&c, 0, 20000);
    u32 gseq, pbase, g0 = 0x73000000;
    lshake(43033, 23607, g0, 65535, 65535, 2, &gseq, &pbase);
    net_test_tcp = c.old;
    UStats s = send_all(43033, 23607, g0, pbase, 20000, 0, 1, "finup");
    assert(s.fin_drops == 1);
    lhost_wait(&c);
    assert(c.h.got == 20000);
}
static void loss_probe(void) {
    LHost c;
    lhost(&c, 1, 300000);
    u32 gseq, pbase;
    lshake(43034, 23608, 0x74000000, 40000, 0, 2, &gseq, &pbase);
    net_test_tcp = c.old;
    LStats s = recv_all(43034, 23608, gseq, pbase, 300000, 0, 0, 1, "probe");
    assert(s.probes >= 2 && s.persist >= 2);
    lhost_wait(&c);
    close_down(43034, 23608, gseq, pbase, 300000);
}
static void loss_tests(void) {
    signal(SIGPIPE, SIG_IGN);
    loss_down(7), loss_down(3), loss_up(7), loss_up(3);
    loss_syn(), loss_findown(), loss_finup(), loss_probe();
}
static int freeport(int type) {
    int fd = socket(AF_INET, type, 0);
    struct sockaddr_in a = {.sin_len = sizeof a, .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof a;
    assert(fd >= 0 && !bind(fd, (void *)&a, len) && !getsockname(fd, (void *)&a, &len));
    int port = ntohs(a.sin_port);
    close(fd);
    return port;
}
/* ---- 82574L: RX filters, VLAN, descriptor write-back, throttling, offload ---- */
static u8 *icmp_gw(const u8 *srcmac) { // echo request to GW from srcmac; reply frame or 0 (sync)
    u8 *p = packet(1, GW, 8);
    if (srcmac)
        memcpy(frame + 6, srcmac, 6);
    p[0] = 8, w(p + 4, 4321), w(p + 2, checksum(p, 8, 0));
    u32 head = rd(RX + 16);
    send_frame(42);
    return rd(RX + 16) == head ? 0 : next();
}
static int dhcp_fire(void) { // DHCP discover; 1 if a broadcast offer landed in the RX ring (sync)
    u8 *p = packet(17, ~0u, 252);
    w(p, 68), w(p + 2, 67), w(p + 4, 252);
    p += 8, p[0] = p[1] = 1, p[2] = 6, d(p + 4, 12345), d(p + 236, 0x63825363);
    p[240] = 53, p[241] = 1, p[242] = 1, p[243] = 255;
    u32 head = rd(RX + 16);
    send_frame(286);
    return rd(RX + 16) != head;
}
static void filters(void) {
    static const u8 own[6] = {2, 0x53, 0x46, 0, 0, 1}, unk[6] = {2, 0x53, 0x46, 0, 0, 0x99},
                    mld[6] = {1, 0, 0x5c, 0, 0, 0xfb};
    u32 rctl = rd(0x100);
    assert(rctl & 2 && rctl & 0x8000); // receiver on, broadcast accept on (from local())
    assert(!icmp_gw(unk)); // unicast to an unknown MAC: no UPE, no RAL match
    wr(0x100, rctl | 8); // UPE
    u8 *b = icmp_gw(unk);
    assert(b && !memcmp(b, unk, 6) && b[23] == 1 && b[34] == 0);
    wr(0x100, rctl);
    wr(0x5408, unk[0] | unk[1] << 8 | unk[2] << 16 | unk[3] << 24);
    wr(0x540c, 0x80000000 | unk[4] | unk[5] << 8); // RAL1 valid exact match
    assert(icmp_gw(unk));
    wr(0x540c, 0);
    assert(!icmp_gw(unk));
    assert(icmp_gw(own)); // learn our own MAC back into client
    int idx = (mld[4] | mld[5] << 8) >> (int[]){4, 3, 2, 0}[(rctl >> 12) & 3] & 4095;
    u32 mta = 0x5200 + (idx >> 5) * 4;
    assert(!(rd(mta) >> (idx & 31) & 1));
    assert(!icmp_gw(mld)); // multicast: no MPE, MTA bit clear
    wr(mta, rd(mta) | 1u << (idx & 31));
    b = icmp_gw(mld);
    assert(b && !memcmp(b, mld, 6));
    wr(mta, rd(mta) & ~(1u << (idx & 31)));
    wr(0x100, rctl | 16); // MPE
    assert(icmp_gw(mld));
    wr(0x100, rctl);
    assert(!icmp_gw(mld));
    assert(icmp_gw(own));
    wr(0x100, rctl & ~0x8000u); // BAM off: broadcast offer dropped
    assert(!dhcp_fire());
    wr(0x100, rctl);
    assert(dhcp_fire());
    static const u8 noproxy[] = {6, 4, 10, 0, 2, 3, 252, 1, '\n', 51}; // the offer says that there is no proxy
    assert(memmem(ram + 0x20000, 64 * 2048, noproxy, sizeof noproxy));
    b = next();
    assert(b[0] == 255 && b[5] == 255 && word(b + 36) == 68);
    wr(0x100, rctl & ~2u); // receiver off
    assert(!icmp_gw(own));
    wr(0x100, rctl);
    assert(icmp_gw(own));
}
static void vlan(void) {
    u8 *p = packet(1, GW, 8); // tagged ICMP echo request; the reply comes back untagged
    p[0] = 8, w(p + 4, 99), w(p + 2, checksum(p, 8, 0));
    memmove(frame + 16, frame + 12, 30), w(frame + 12, 0x8100), w(frame + 14, 5);
    send_frame(46);
    u8 *b = next();
    assert(word(b + 12) == 0x800 && b[23] == 1 && b[34] == 0 && word(b + 38) == 99);
    packet(0, 0, 8); // tagged ARP request to GW
    w(frame + 12, 0x806), d(frame + 14, 0x10800), d(frame + 18, 0x6040001);
    memcpy(frame + 22, frame + 6, 6), d(frame + 28, GUEST), d(frame + 38, GW);
    memmove(frame + 16, frame + 12, 30), w(frame + 12, 0x8100), w(frame + 14, 7);
    send_frame(46);
    b = next();
    assert(word(b + 12) == 0x806 && word(b + 20) == 2 && dword(b + 28) == GW);
}
static u32 *rxdesc_at(u32 i) { return (void *)(ram + 0x1000 + i * 16); }
static void rxdesc(void) {
    u8 *p = packet(1, GW, 8); // legacy: addr kept, len/csum, status at +4, vlan zero
    p[0] = 8, w(p + 2, checksum(p, 8, 0));
    wr(0x5008, 0), ext = 0, wr(0x5000, 0x300);
    send_frame(42);
    u32 *r = rxdesc_at(rx);
    assert(r[0] == 0x20000 + rx * 2048 && !r[1]);
    assert((r[2] & 65535) == 60 && !(r[2] >> 16));
    assert((r[3] & 255) == 0x43 && !((r[3] >> 8) & 255) && !(r[3] >> 16)); // DD|EOP|IPCS
    next();
    wr(0x5000, 0);
    p = packet(1, GW, 8), p[0] = 8, w(p + 2, checksum(p, 8, 0));
    send_frame(42);
    assert((rxdesc_at(rx)[3] & 255) == 3); // RXCSUM off: DD|EOP only
    next();
    wr(0x5000, 0x300);
    assert(dhcp_fire()); // legacy UDP: DD|EOP|IPCS|IXSM|UDPCS
    r = rxdesc_at(rx);
    assert((r[3] & 255) == 0x73 && (r[2] & 65535) == 342);
    next();
    wr(0x5008, 0x8000), ext = 1; // extended: RSS info qword, status/length qword
    p = packet(1, GW, 8), p[0] = 8, w(p + 2, checksum(p, 8, 0));
    send_frame(42);
    r = rxdesc_at(rx);
    assert(!r[0] && !r[1] && (r[2] & 255) == 0x43 && !(r[2] >> 16));
    assert((r[3] & 65535) == 60 && !(r[3] >> 16));
    next();
    wr(0x5000, 0x2300), wr(0x5818, 0x20001), wr(0x5c00, 0); // RSS on, zero key: type 2, queue 0
    assert(dhcp_fire());
    r = rxdesc_at(rx);
    assert(r[0] == 2 && !r[1] && (r[2] & 255) == 0x73 && (r[3] & 65535) == 342);
    next();
    wr(0x5818, 0), wr(0x5000, 0x300);
    u32 rctl = rd(0x100);
    wr(0x5008, 0), ext = 0;
    wr(0x100, (rctl & ~(3u << 16)) | 3u << 16); // BSIZE 256: one DHCP offer, two descriptors
    assert(dhcp_fire());
    u32 i0 = rx, i1 = (rx + 1) % NR;
    u32 *d0 = rxdesc_at(i0), *d1 = rxdesc_at(i1);
    assert((d0[2] & 65535) == 256 && (d0[3] & 255) == 1); // DD only, no EOP
    assert((d1[2] & 65535) == 86 && (d1[3] & 255) == 0x73);
    u8 *f0 = ram + 0x20000 + i0 * 2048;
    assert(word(f0 + 12) == 0x800 && f0[23] == 17 && word(f0 + 36) == 68);
    *(u64 *)d0 = 0x20000 + i0 * 2048, *(u64 *)d1 = 0x20000 + i1 * 2048, d0[2] = d0[3] = d1[2] = d1[3] = 0;
    wr(RX + 24, i0), rx = (i0 + 1) % NR, wr(RX + 24, i1), rx = (i1 + 1) % NR;
    wr(0x5008, 0x8000), ext = 1;
    assert(dhcp_fire());
    i0 = rx, i1 = (rx + 1) % NR, d0 = rxdesc_at(i0), d1 = rxdesc_at(i1);
    assert((d0[2] & 255) == 1 && (d0[3] & 65535) == 256);
    assert((d1[2] & 255) == 0x73 && (d1[3] & 65535) == 86);
    *(u64 *)d0 = 0x20000 + i0 * 2048, *(u64 *)d1 = 0x20000 + i1 * 2048, d0[2] = d0[3] = d1[2] = d1[3] = 0;
    wr(RX + 24, i0), rx = (i0 + 1) % NR, wr(RX + 24, i1), rx = (i1 + 1) % NR;
    wr(0x100, rctl);
}
static void spin_irq(int *flag) {
    for (u64 dl = host_ns() + 50000000ull; !*flag && host_ns() < dl;) {
        pc_unlock(), usleep(200), pc_lock(), net_poll();
    }
}
static void spin_msg(int target) {
    for (u64 dl = host_ns() + 50000000ull; messages < target && host_ns() < dl;) {
        pc_unlock(), usleep(200), pc_lock(), net_poll();
    }
}
static void throttle(void) {
    pci[0x82] = pci[0xa3] = 0, net_config(); // legacy INTx
    wr(0xd8, ~0u), rd(0xc0);
    wr(0xc4, 0x10004);
    assert(rd(0xc4) == 4); // ITR upper bits read as zero
    wr(0xc4, 4000), wr(0xd0, 4), wr(0xc8, 4);
    assert(irq);
    rd(0xc0);
    assert(!irq);
    u64 t0 = host_ns();
    wr(0xc8, 4);
    assert(!irq && (rd(0xc8) & 4)); // cause held by the ITR window
    spin_irq(&irq);
    assert(irq && host_ns() >= t0 + 700000); // 4000 * 256ns = 1.024ms
    rd(0xc0);
    wr(0xc4, 0);
    pci[5] |= 4; // INTx disable in PCI command
    wr(0xc8, 4);
    assert(!irq);
    pci[5] &= ~4;
    wr(0xd0, 4);
    spin_irq(&irq); // the previous ITR window may still be open
    assert(irq);
    rd(0xc0);
    pci[0x82] = 1, net_config(); // MSI, same ITR
    wr(0xc4, 4000), wr(0xd0, 4);
    int m0 = messages;
    wr(0xc8, 4);
    assert(messages == m0 + 1 && vector == 70);
    rd(0xc0);
    wr(0xc8, 4);
    assert(messages == m0 + 1);
    spin_msg(m0 + 2);
    assert(messages == m0 + 2);
    rd(0xc0);
    pci[0x82] = 0, pci[0xa3] = 128, net_config(); // MSI-X
    u32 e2[4] = {0xfee00000, 0, 73, 0};
    net_mmio(3, 32, e2, 16, 1); // entry 2
    wr(0xe4, 10), wr(0xdc, 0), wr(0xe0, 0), wr(0xd8, ~0u), wr(0xc0, ~0u); // IVAR cause0 -> entry2
    wr(0xf0, 0x10000 | 4000);
    assert(rd(0xf0) == 4000); // EITR2 upper bits read as zero
    wr(0xd0, 1 << 20);
    m0 = messages;
    wr(0xc8, 1 << 20);
    assert(messages == m0 + 1 && vector == 73);
    assert((rd(0xc8) & (1 << 20)) && (rd(0xd0) & (1 << 20))); // EIAC/IAM off: ICR and IMS stay
    wr(0xc0, 1 << 20);
    wr(0xc8, 1 << 20);
    assert(messages == m0 + 1); // EITR2 holds it
    spin_msg(m0 + 2);
    assert(messages == m0 + 2);
    wr(0xc0, 1 << 20), wr(0xf0, 0), wr(0xdc, 1 << 20);
    wr(0xc8, 1 << 20);
    spin_msg(m0 + 3); // the previous EITR2 window may still be open
    assert(messages == m0 + 3);
    assert(!(rd(0xc8) & (1 << 20)) && !(rd(0xd0) & (1 << 20))); // EIAC clears ICR and masks IMS
    wr(0xdc, 0), wr(0xd0, 1 << 20);
    assert(messages == m0 + 3);
    wr(0x18, 1 << 24), wr(0xe0, 1 << 20);
    wr(0xc8, 1 << 20);
    assert(messages == m0 + 4);
    assert((rd(0xc8) & (1 << 20)) && !(rd(0xd0) & (1 << 20))); // IAM masks IMS, ICR stays
    wr(0x18, 0), wr(0xe0, 0), wr(0xc0, 1 << 20), wr(0xd0, 1 << 20);
    // CTRL_EXT bit 27: ack() auto-masks IAM bits in IMS when an active interrupt is acknowledged via ICR.
    wr(0x18, 1 << 27), wr(0xe0, 4);
    wr(0xd8, ~0u), wr(0xc0, ~0u);
    wr(0xd0, 4), wr(0xc8, 4);
    assert(rd(0xd0) & 4);
    wr(0xc0, 4);
    assert(!(rd(0xd0) & 4)); // IAM masked LSC out of IMS on ack
    wr(0x18, 0), wr(0xe0, 0), wr(0xc0, ~0u), wr(0xd8, ~0u), wr(0xd0, 1 << 20);
    pci[0xa3] = 128 | 64, net_config(); // MSI-X function mask
    wr(0xc8, 1 << 20);
    u32 pba;
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(messages == m0 + 4 && (pba & 4));
    pci[0xa3] = 128, net_config();
    assert(messages == m0 + 5 && vector == 73);
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(!(pba & 4));
    wr(0xc0, 1 << 20);
    e2[3] = 1, net_mmio(3, 32, e2, 16, 1); // masked entry: PBA bit, delivered on unmask
    wr(0xc8, 1 << 20);
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(messages == m0 + 5 && (pba & 4));
    e2[3] = 0, net_mmio(3, 32, e2, 16, 1);
    assert(messages == m0 + 6);
    // Linux e1000e sets CTRL_EXT bit 31 (PBA_CLR) and relies on ICR read-to-clear when asserted
    // (otherwise LSC stays stuck, the link flaps, and DNS fails), and on IMS clearing MSI-X pending bits.
    wr(0xd8, ~0u), wr(0xc0, ~0u);
    pci[0x82] = 0, pci[0xa3] = 128, net_config(); // MSI-X on
    wr(0x18, 1u << 31);                           // CTRL_EXT.PBA_CLR
    wr(0xd0, 4);                                  // IMS: LSC
    wr(0xc8, 4);                                  // ICS: raise LSC
    u32 icr = rd(0xc0);                           // asserted read must set bit 31 and clear LSC
    assert((icr & 0x80000004u) == 0x80000004u);
    assert(!(rd(0xc8) & 4));                      // ICS reflects ICR without clearing

    // With CTRL_EXT bit 31 set, writing IMS for queue cause 0 clears its MSI-X pending PBA bit.
    wr(0xe4, 10);                                 // IVAR: cause 0 -> entry 2
    wr(0xd8, ~0u), wr(0xc0, ~0u);
    e2[3] = 1, net_mmio(3, 32, e2, 16, 1);        // mask entry 2
    wr(0xd0, 1 << 20);
    wr(0xc8, 1 << 20);
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(pba & 4);
    wr(0xc0, 1 << 20);                            // clear cause; PBA stays latched while masked
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(pba & 4);
    wr(0xd0, 1 << 20);                            // IMS write clears pending bit under PBA_CLR
    net_mmio(3, 0x2000, &pba, 4, 0);
    assert(!(pba & 4));
    e2[3] = 0, net_mmio(3, 32, e2, 16, 1);
    wr(0x18, 0), wr(0xc0, ~0u), wr(0xd8, ~0u), wr(0xe4, 0), wr(0xf0, 0);
    pci[0xa3] = pci[0x82] = 0, net_config();
    wr(0xc4, 0), rd(0xc0);
    assert(!irq);
}
static void dns_offload(int sport_, int mode) { // 0 legacy IP insert, 1 ext both, 2 ext IP only
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    net_test_dns = pair[0];
    u8 *p = packet(17, GW + 1, 25);
    w(p, sport_), w(p + 2, 53), w(p + 4, 25), w(p + 6, 0);
    w(p + 8, 0x4321), w(p + 12, 1), w(p + 21, 1), w(p + 23, 1);
    if (mode == 1)
        w(p + 6, ~checksum(frame + 26, 8, 17 + 25)); // pseudo-header sum: the NIC insert adds the segment
    else
        w(p + 6, checksum(frame + 26, 33, 17 + 25)); // UDP checksum done by hand
    w(frame + 24, 0); // IP checksum left for the NIC
    if (!mode)
        post(0x4000, 0x0f180000 | 59, 14 << 8);
    else {
        post(0x000028220021180eull, 0x20000000, 0);
        post(0x4000, 0x2b100000 | 59, mode == 1 ? 0x300 : 0x100);
    }
    u8 reply[17];
    assert(read(pair[1], reply, 17) == 17 && word(reply) == 0x4321); // hook verified both checksums
    reply[2] = 0x81, reply[3] = 0x80;
    assert(write(pair[1], reply, 17) == 17);
    u8 *b = next();
    assert(word(b + 34) == 53 && word(b + 36) == sport_ && !memcmp(b + 42, reply, 17));
    close(pair[1]);
}
static u8 expay[3000];
static void offload(void) {
    dns_offload(1235, 0), dns_offload(1236, 1), dns_offload(1237, 2);
    u8 *f = ram + 0x8000; // one 3000-byte TCP payload, TSO at MSS 1460 into three segments
    memset(f, 0, 54 + 3000);
    memcpy(f, "\2SF\0\0\2\2SF\0\0\1", 12), w(f + 12, 0x800);
    f[14] = 0x45, w(f + 16, 3040), w(f + 18, 111), w(f + 20, 0x4000), f[22] = 64, f[23] = 6;
    d(f + 26, GUEST), d(f + 30, PEER);
    u8 *t = f + 34;
    w(t, 40000), w(t + 2, sport), d(t + 4, 777), t[12] = 80, t[13] = 0x18, w(t + 14, 1000);
    for (int i = 0; i < 3000; i++)
        f[54 + i] = i * 7 + 3;
    memcpy(expay, f + 54, 3000);
    capn = 0, capon = 1;
    post(0x000032220021180eull, 0x20000000, 1460 << 16 | 54 << 8); // context: MSS + header length in its tail
    post(0x8000, 0x24100000 | 2000, 0x300);
    post(0x8000 + 2000, 0x2f100000 | 1054, 0x300);
    capon = 0;
    assert(capn == 3);
    int lens[3] = {1514, 1514, 134};
    for (int k = 0; k < 3; k++) {
        u8 *c = cap[k];
        assert(caplen[k] == lens[k] && word(c + 12) == 0x800 && word(c + 16) == lens[k] - 14);
        assert(word(c + 18) == 111 + k && dword(c + 38) == 777 + 1460 * k);
        assert(c[47] == (k < 2 ? 0x10 : 0x18)); // PSH only on the last segment
        assert(!memcmp(c + 54, expay + 1460 * k, lens[k] - 54));
    } // the output hook has already verified IP and TCP checksums of every segment
    assert(rd(0x40f8) == 1); // TSO counter; the read also resets it for connection()
    next(), next(), next(); // the router's replies, one per segment
}

static u16 microwire(int at, int n, u16 *out) { // reads n words of the 82540EM's EEPROM through EECD
    u32 cmd = 6 << 6 | at;
    wr(0x10, 2);
    for (int i = 8; i >= 0; i--) {
        u32 b = 2 | (cmd >> i & 1) << 2;
        wr(0x10, b), wr(0x10, b | 1), wr(0x10, b);
    }
    assert(!(rd(0x10) & 8)); // a zero comes before the first word
    for (int k = 0; k < n; k++) {
        out[k] = 0;
        for (int i = 0; i < 16; i++)
            wr(0x10, 3), out[k] = out[k] << 1 | (rd(0x10) >> 3 & 1), wr(0x10, 2);
    }
    wr(0x10, 0);
    return out[0];
}
static void old_card(void) { // the 82540EM of a machine with a legacy BIOS (Windows XP)
    u8 id[4] = {pci[0], pci[1], pci[2], pci[3]}, cap = pci[0x82];
    pci[0] = 0x86, pci[1] = 0x80, pci[2] = 0x0e, pci[3] = 0x10, pci[0x82] = 1; // no message interrupts, whatever is there
    net_reset(), net_config(), messages = ext = irq = 0, rx = tx = 0;
    u16 words[65], total = 0;
    for (int k = 0; k < 64; k++) {
        wr(0x14, k << 8 | 1);
        u32 v = rd(0x14);
        assert(v & 16 && (v >> 8 & 63) == (u32)k);
        words[k] = v >> 16, total += words[k];
    }
    assert(total == 0xbaba && words[13] == 0x100e && words[11] == 0x1e && words[14] == 0x8086);
    u16 all[65];
    microwire(0, 65, all);
    assert(!memcmp(all, words, 128) && all[64] == words[0]); // goes round
    assert(microwire(13, 1, all) == 0x100e && microwire(63, 1, all) == words[63]);
    assert(!(rd(8) & 1 << 19) && (rd(8) & 2));
    wr(0x20, 1 << 27 | 1 << 21 | 3 << 16); // PHY ID
    assert((rd(0x20) & 0xffff) == 0xc20);
    // the plain interrupt line, with none of the queues' causes; reading the cause clears it
    wr(0xd8, ~0u), rd(0xc0), wr(0xc4, 0), wr(0xd0, 0x1ffffff), wr(0xc8, 0x1f00004);
    assert(irq && !messages && rd(0xc0) == 4 && !irq && !rd(0xc0));
    pci[0x82] = 0;
    rings(), offload(); // connection() needs the echo thread, which serves one connection only
    memcpy(pci, id, 4), pci[0x82] = cap;
}
/* ---- IPv6 tests ---- */
static const u8 R_LL6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const u8 R_ULA6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const u8 DNS6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};
static const u8 G_LL6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15};
static const u8 G_ULA6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x15};
static const u8 PEER6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
static const u8 ALL_RTR6[16] = {0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const u8 ALL_NODE6[16] = {0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
static const u8 UNSPEC6[16] = {0};

static int fake_ip6_route;
static int test_ip6_route_cb(void) { return __atomic_load_n(&fake_ip6_route, __ATOMIC_ACQUIRE); }
static u16 csum6_pseudo(const u8 src[16], const u8 dst[16], int proto, int len) {
    u32 s = (u32)(len >> 16) + (u32)(len & 65535) + (u32)proto;
    for (int i = 0; i < 16; i += 2)
        s += (u32)word(src + i) + (u32)word(dst + i);
    while (s > 65535)
        s = (s >> 16) + (s & 65535);
    return (u16)s;
}
static u16 csum6(const u8 src[16], const u8 dst[16], int proto, const u8 *p, int n) {
    return checksum(p, n, csum6_pseudo(src, dst, proto, n));
}
static u8 *packet6(int proto, const u8 src[16], const u8 dst[16], int hop, int n) {
    memset(frame, 0, 54 + n);
    memcpy(frame, "\2SF\0\0\2\2SF\0\0\1", 12);
    w(frame + 12, 0x86dd);
    d(frame + 14, 0x60000000u), w(frame + 18, n), frame[20] = proto, frame[21] = hop;
    memcpy(frame + 22, src, 16), memcpy(frame + 38, dst, 16);
    return frame + 54;
}
static int server6(int type, int *port) {
    int fd = socket(AF_INET6, type, 0);
    if (fd < 0)
        goto fallback;
    int one = 1;
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
    struct sockaddr_in6 a = {.sin6_len = sizeof a, .sin6_family = AF_INET6, .sin6_addr = in6addr_loopback};
    socklen_t len = sizeof a;
    if (bind(fd, (void *)&a, len)) {
        assert(errno == EPERM || errno == EACCES || errno == EADDRNOTAVAIL);
        close(fd);
        goto fallback;
    }
    assert(!getsockname(fd, (void *)&a, &len));
    *port = ntohs(a.sin6_port);
    if (type == SOCK_STREAM)
        assert(!listen(fd, 2));
    return fd;
fallback:;
    int pair[2];
    assert(!socketpair(AF_UNIX, type, 0, pair));
    if (type == SOCK_STREAM)
        net_test_tcp6 = pair[0], *port = 2346;
    else
        net_test_udp6 = pair[0], *port = 3457;
    return pair[1];
}
static int stream6 = -1, dg6 = -1, sport6, dport6;
static void *echo6(void *arg) {
    (void)arg;
    struct sockaddr_in6 a;
    socklen_t len = sizeof a;
    u8 buf[8192];
    int n = recvfrom(dg6, buf, sizeof buf, 0, (void *)&a, &len);
    assert(n == 8 && !memcmp(buf, "dgram_v6", 8));
    assert((net_test_udp6 < 0 ? sendto(dg6, buf, n, 0, (void *)&a, len) : write(dg6, buf, n)) == n);
    int fd = net_test_tcp6 < 0 ? accept(stream6, 0, 0) : dup(stream6);
    if (net_test_tcp6 >= 0)
        close(stream6), stream6 = -1;
    assert(fd >= 0);
    while ((n = read(fd, buf, sizeof buf)) > 0)
        assert(write(fd, buf, n) == n);
    assert(!n && write(fd, "bye6", 4) == 4);
    close(fd);
    return 0;
}
static void tcp6_send(const u8 src[16], const u8 dst[16], u16 lp, u16 rp, u32 sq, u32 ak, int flags, int win, const u8 *data, int len) {
    int h = flags == 2 ? 28 : 20;
    u8 *p = packet6(6, src, dst, 64, h + len);
    w(p, lp), w(p + 2, rp), d(p + 4, sq), d(p + 8, ak);
    p[12] = h << 2, p[13] = flags, w(p + 14, win);
    if (flags == 2)
        d(p + 20, 0x020405a0), d(p + 24, 0x01030302);
    if (len)
        memcpy(p + h, data, len);
    w(p + 16, csum6(src, dst, 6, p, h + len));
    send_frame(54 + h + len);
}
static u8 *payload6(void) {
    u8 *b;
    do {
        b = next();
        assert(word(b + 12) == 0x86dd && b[20] == 6);
    } while (b[54 + 13] == 16 && word(b + 18) == 20);
    return b;
}
static void check_ra(const u8 *b, int expect_life, int expect_opts) {
    assert(word(b + 12) == 0x86dd && b[20] == 58 && b[21] == 255);
    assert(!memcmp(b + 22, R_LL6, 16) && word(b + 18) == (expect_opts ? 88 : 32));
    const u8 *ra = b + 54;
    assert(ra[0] == 134 && ra[1] == 0 && ra[4] == 64 && ra[5] == 0);
    assert(word(ra + 6) == expect_life);
    assert(ra[16] == 1 && ra[17] == 1 && !memcmp(ra + 18, "\2SF\0\0\2", 6)); // SLLAO
    assert(ra[24] == 5 && ra[25] == 1 && dword(ra + 28) == 1500);            // MTU 1500
    if (expect_opts) {
        assert(ra[32] == 3 && ra[33] == 4 && ra[34] == 64 && ra[35] == 0xc0); // Prefix /64 L|A
        assert(dword(ra + 36) == (u32)(expect_life ? 86400 : 7200));
        assert(dword(ra + 40) == (u32)(expect_life ? 14400 : 0));
        assert(!memcmp(ra + 48, R_ULA6, 8));
        assert(ra[64] == 25 && ra[65] == 3 && !memcmp(ra + 72, DNS6, 16));    // RDNSS
        assert(dword(ra + 68) == (u32)expect_life);
    }
}
static int file_has(const char *path, const char *needle) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(!fseek(f, 0, SEEK_END));
    long sz = ftell(f);
    assert(sz > 0);
    rewind(f);
    u8 *buf = malloc((size_t)sz);
    assert(buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    size_t nlen = strlen(needle);
    int found = 0;
    for (long i = 0; i + (long)nlen <= sz; i++)
        if (!memcmp(buf + i, needle, nlen)) {
            found = 1;
            break;
        }
    free(buf);
    return found;
}
static void ipv6_tests(void) {
    // 0. Pre-IPv6 snapshot (no net.rst6, no net.ip6) must load cleanly.
    {
        net_test_ip6_route = 0;
        net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
        char spath[1024];
        Snap *s = bad_snap(spath);
        snap_clock = host_ns();
        net_save(s);
        assert(!snap_close(s));
        assert(file_has(spath, "net.rst") && !file_has(spath, "net.rst6") && !file_has(spath, "net.ip6"));
        load_snap(spath);
        rx = rd(RX + 16), tx = rd(TX + 16);
        u32 h0 = rd(RX + 16);
        net_poll();
        assert(rd(RX + 16) == h0);
    }

    // 1a. RS before first probe completes (ip6_up == -1): deferred until probe finishes, then answered to solicitor.
    // With route down since start: lifetime 0, NO prefix or RDNSS options.
    net_test_ip6_route = 0;
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
    wr(0x100, rd(0x100) | 16); // MPE: accept 33:33:00:00:00:01 unsolicited RAs
    u32 head = rd(RX + 16);
    u8 *p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    assert(rd(RX + 16) == head); // held until first probe finishes
    __atomic_store_n(&fake_ip6_route, 0, __ATOMIC_RELEASE);
    net_test_ip6_route = test_ip6_route_cb;
    memcpy(net_test_addr6, PEER6, 16);
    net_test_ip6_recheck();
    u8 *b = next();
    assert(!memcmp(b, "\2SF\0\0\1", 6) && !memcmp(b + 38, G_LL6, 16));
    check_ra(b, 0, 0);

    // Subsequent RS while never up also omits prefix and RDNSS.
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    b = next();
    assert(!memcmp(b + 38, G_LL6, 16));
    check_ra(b, 0, 0);

    // 1b. RS before first probe when route IS up: answered to solicitor's own address with lifetime 1800 + options.
    net_test_ip6_route = 0;
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
    wr(0x100, rd(0x100) | 16);
    head = rd(RX + 16);
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    assert(rd(RX + 16) == head);
    __atomic_store_n(&fake_ip6_route, 1, __ATOMIC_RELEASE);
    net_test_ip6_route = test_ip6_route_cb;
    net_test_ip6_recheck();
    b = next();
    assert(!memcmp(b, "\2SF\0\0\1", 6) && !memcmp(b + 38, G_LL6, 16));
    check_ra(b, 1800, 1);

    // Route goes down: sends exactly IP6_DOWN_RAS (3) lifetime-0 RAs to ff02::1, then stops; comes up again.
    __atomic_store_n(&fake_ip6_route, 0, __ATOMIC_RELEASE);
    net_test_ip6_recheck();
    for (int k = 0; k < 3; k++) {
        if (k > 0)
            net_test_ip6_age_ra(11000000000ull);
        b = next();
        assert(!memcmp(b, "\x33\x33\x00\x00\x00\x01", 6) && !memcmp(b + 38, ALL_NODE6, 16));
        check_ra(b, 0, 1);
    }
    head = rd(RX + 16);
    net_test_ip6_age_ra(11000000000ull);
    pc_unlock(), usleep(10000), pc_lock();
    net_poll();
    assert(rd(RX + 16) == head);
    __atomic_store_n(&fake_ip6_route, 1, __ATOMIC_RELEASE);
    net_test_ip6_recheck();
    b = next();
    assert(!memcmp(b, "\x33\x33\x00\x00\x00\x01", 6) && !memcmp(b + 38, ALL_NODE6, 16));
    check_ra(b, 1800, 1);

    // RS with unspecified source (::) -> RA sent to ff02::1 with lifetime 1800.
    p = packet6(58, UNSPEC6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(UNSPEC6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    b = next();
    assert(!memcmp(b + 38, ALL_NODE6, 16));
    check_ra(b, 1800, 1);

    // 2. DAD and NS/NA.
    // DAD for guest's own address: MUST NOT answer.
    head = rd(RX + 16);
    p = packet6(58, UNSPEC6, ALL_NODE6, 255, 24);
    p[0] = 135, memcpy(p + 8, G_ULA6, 16);
    w(p + 2, csum6(UNSPEC6, ALL_NODE6, 58, p, 24));
    send_frame(78);
    assert(rd(RX + 16) == head);

    // DAD for router's address: answered with NA to ff02::1 (R|O, no S).
    p = packet6(58, UNSPEC6, ALL_NODE6, 255, 24);
    p[0] = 135, memcpy(p + 8, R_LL6, 16);
    w(p + 2, csum6(UNSPEC6, ALL_NODE6, 58, p, 24));
    send_frame(78);
    b = next();
    assert(b[20] == 58 && b[21] == 255 && b[54] == 136 && b[58] == 0xa0);
    assert(!memcmp(b + 38, ALL_NODE6, 16) && !memcmp(b + 62, R_LL6, 16));

    // Solicited NS for router LL, router ULA, and DNS -> NA with R|S|O and TLLAO.
    const u8 *targets[3] = {R_LL6, R_ULA6, DNS6};
    for (int k = 0; k < 3; k++) {
        p = packet6(58, G_LL6, targets[k], 255, 32);
        p[0] = 135, memcpy(p + 8, targets[k], 16);
        p[24] = 1, p[25] = 1, memcpy(p + 26, "\2SF\0\0\1", 6);
        w(p + 2, csum6(G_LL6, targets[k], 58, p, 32));
        send_frame(86);
        b = next();
        assert(b[20] == 58 && b[21] == 255 && b[54] == 136 && b[58] == 0xe0);
        assert(!memcmp(b + 22, targets[k], 16) && !memcmp(b + 38, G_LL6, 16));
        assert(!memcmp(b + 62, targets[k], 16) && b[78] == 2 && !memcmp(b + 80, "\2SF\0\0\2", 6));
    }
    // NS for unknown address -> no reply.
    u8 other6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x99};
    head = rd(RX + 16);
    p = packet6(58, G_LL6, other6, 255, 24);
    p[0] = 135, memcpy(p + 8, other6, 16);
    w(p + 2, csum6(G_LL6, other6, 58, p, 24));
    send_frame(78);
    assert(rd(RX + 16) == head);

    // Unsolicited NA from guest announcing a second address (learned, no reply).
    u8 g2[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x42};
    p = packet6(58, g2, ALL_NODE6, 255, 24);
    p[0] = 136, memcpy(p + 8, g2, 16);
    w(p + 2, csum6(g2, ALL_NODE6, 58, p, 24));
    send_frame(78);
    assert(rd(RX + 16) == head);

    // 3. ICMPv6 Echo to router LL, router ULA, and DNS.
    for (int k = 0; k < 3; k++) {
        p = packet6(58, G_ULA6, targets[k], 64, 12);
        p[0] = 128, w(p + 4, 0x1234 + k), w(p + 6, 7), memcpy(p + 8, "ping", 4);
        w(p + 2, csum6(G_ULA6, targets[k], 58, p, 12));
        send_frame(66);
        b = next();
        assert(b[20] == 58 && b[54] == 129 && b[55] == 0);
        assert(!memcmp(b + 22, targets[k], 16) && !memcmp(b + 38, G_ULA6, 16));
        assert(word(b + 58) == 0x1234 + k && word(b + 60) == 7 && !memcmp(b + 62, "ping", 4));
    }

    // 4. Extension headers (Hop-by-Hop + Routing segs=0 + DestOpts) skipped; Routing segs>0 and Fragment dropped.
    p = packet6(0, G_ULA6, R_ULA6, 64, 8 + 8 + 8 + 12);
    p[0] = 43, p[1] = 0;                   // Hop-by-Hop (8 bytes) -> Routing
    p[8] = 60, p[9] = 0, p[10] = 0, p[11] = 0; // Routing (8 bytes, segs=0) -> DestOpts
    p[16] = 58, p[17] = 0;                 // DestOpts (8 bytes) -> ICMPv6
    p[24] = 128, w(p + 28, 0x5555), memcpy(p + 32, "opts", 4);
    w(p + 26, csum6(G_ULA6, R_ULA6, 58, p + 24, 12));
    send_frame(54 + 36);
    b = next();
    assert(b[20] == 58 && b[54] == 129 && word(b + 58) == 0x5555 && !memcmp(b + 62, "opts", 4));

    head = rd(RX + 16);
    p = packet6(43, G_ULA6, R_ULA6, 64, 8 + 8);
    p[0] = 58, p[1] = 0, p[3] = 1; // Routing with Segments Left = 1: dropped
    p[8] = 128;
    send_frame(54 + 16);
    assert(rd(RX + 16) == head);

    p = packet6(44, G_ULA6, R_ULA6, 64, 8 + 8); // Fragment header: dropped
    p[0] = 58, p[8] = 128;
    send_frame(54 + 16);
    assert(rd(RX + 16) == head);

    // 5. DNS over IPv6 to router's DNS address.
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        net_test_dns = pair[0];
        p = packet6(17, G_ULA6, DNS6, 64, 25);
        w(p, 5301), w(p + 2, 53), w(p + 4, 25);
        w(p + 8, 0x6677), w(p + 12, 1), w(p + 21, 28), w(p + 23, 1); // AAAA query
        w(p + 6, csum6(G_ULA6, DNS6, 17, p, 25));
        send_frame(54 + 25);
        u8 reply[17];
        assert(read(pair[1], reply, 17) == 17 && !memcmp(reply, p + 8, 17));
        reply[2] = 0x81, reply[3] = 0x80;
        assert(write(pair[1], reply, 17) == 17);
        b = next();
        assert(b[20] == 17 && !memcmp(b + 22, DNS6, 16) && !memcmp(b + 38, G_ULA6, 16));
        assert(word(b + 54) == 53 && word(b + 56) == 5301 && !memcmp(b + 62, reply, 17));
        close(pair[1]), net_test_dns = -1;
    }

    // 6. UDP & TCP both ways over IPv6 against a local ::1 listener + RXCSUM status.
    stream6 = server6(SOCK_STREAM, &sport6), dg6 = server6(SOCK_DGRAM, &dport6);
    pthread_t th6;
    assert(!pthread_create(&th6, 0, echo6, 0));

    // UDP with extended TX checksum offload (TXSM only, no IXSM for IPv6).
    wr(0x5008, 0), ext = 0, wr(0x5000, 0x300); // legacy RX descriptors to inspect RXCSUM status
    p = packet6(17, G_ULA6, PEER6, 64, 16);
    w(p, 4444), w(p + 2, dport6), w(p + 4, 16), memcpy(p + 8, "dgram_v6", 8);
    // Pre-seed pseudo-header sum (not inverted) for TXSM offload.
    w(p + 6, csum6_pseudo(G_ULA6, PEER6, 17, 16));
    // Context: TUCSS=54, TUCSO=60, TUCSE=0, TUCMD: DEXT=1, IP=0, TCP=0
    post((u64)60 << 40 | (u64)54 << 32, 0x20000000, 0);
    capn = 0, capon = 1;
    post(0x4000, 0x2b100000 | (54 + 16), 0x200); // POPTS = TXSM (bit 1)
    capon = 0;
    assert(capn == 1 && !csum6(G_ULA6, PEER6, 17, cap[0] + 54, 16));
    while (rd(RX + 16) == rx)
        wait_poll();
    assert((rxdesc_at(rx)[3] & 255) == 0x33); // IPv6 UDP: DD|EOP|UDPCS|TCPCS (0x33), NO IPCS (0x40)
    b = next();
    assert(b[20] == 17 && !memcmp(b + 22, PEER6, 16) && !memcmp(b + 38, G_ULA6, 16));
    assert(word(b + 54) == dport6 && word(b + 56) == 4444 && !memcmp(b + 62, "dgram_v6", 8));

    // TCP over IPv6: handshake with extended RX descriptors (RFCTL EXSTEN) + RXCSUM check,
    // multi-segment data both ways (plain TSO + TSO with extension header), and close.
    wr(0x5008, 0x8000), ext = 1, wr(0x5000, 0x300); // extended RX descriptors
    u32 gseq6 = 0x1000, gack6 = 0;
    tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, 0, 2, 1000, 0, 0);
    while (rd(RX + 16) == rx)
        wait_poll();
    assert((rxdesc_at(rx)[2] & 255) == 0x23); // extended RX: IPv6 TCP DD|EOP|TCPCS (0x23), NO IPCS (0x40)
    b = next();
    assert(b[20] == 6 && !memcmp(b + 22, PEER6, 16) && !memcmp(b + 38, G_ULA6, 16));
    assert(b[54 + 13] == 0x12 && dword(b + 54 + 8) == gseq6 + 1 && dword(b + 54 + 20) == 0x020405a0u);
    gack6 = dword(b + 54 + 4) + 1, gseq6++;
    tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 16, 65535, 0, 0);

    // Send 3000 bytes via IPv6 TSO (MSS=1440, HDRLEN=74) and verify segments + echoed data.
    u8 *f6 = ram + 0x8000;
    memset(f6, 0, 74 + 3000);
    memcpy(f6, "\2SF\0\0\2\2SF\0\0\1", 12), w(f6 + 12, 0x86dd);
    d(f6 + 14, 0x60000000u), w(f6 + 18, 20 + 3000), f6[20] = 6, f6[21] = 64;
    memcpy(f6 + 22, G_ULA6, 16), memcpy(f6 + 38, PEER6, 16);
    u8 *t6 = f6 + 54;
    w(t6, 41000), w(t6 + 2, sport6), d(t6 + 4, gseq6), d(t6 + 8, gack6);
    t6[12] = 0x50, t6[13] = 0x18, w(t6 + 14, 65535);
    for (int i = 0; i < 3000; i++)
        f6[74 + i] = (u8)(i * 11 + 5);
    rd(0x40f8); // clear TSCTC
    capn = 0, capon = 1;
    // Context: IPCSS=14, TUCSS=54, TUCMD: DEXT=1|TSE=1|TCP=1|IP=0 (0x25), HDRLEN=74, MSS=1440
    post((u64)54 << 32 | 14, 0x25000000, 1440 << 16 | 74 << 8);
    post(0x8000, 0x24100000 | 1500, 0x200);
    post(0x8000 + 1500, 0x2f100000 | (74 + 3000 - 1500), 0x200);
    capon = 0;
    assert(capn == 3 && rd(0x40f8) == 1);
    int lens6[3] = {1514, 1514, 194};
    for (int k = 0; k < 3; k++) {
        u8 *c = cap[k];
        assert(caplen[k] == lens6[k] && word(c + 12) == 0x86dd && word(c + 18) == lens6[k] - 54);
        assert(dword(c + 58) == gseq6 + (u32)(1440 * k));
        assert(c[67] == (k < 2 ? 0x10 : 0x18));
        assert(!csum6(G_ULA6, PEER6, 6, c + 54, lens6[k] - 54));
        assert(!memcmp(c + 74, f6 + 74 + 1440 * k, lens6[k] - 74));
    }
    gseq6 += 3000;
    for (int done = 0; done < 3000;) {
        b = payload6();
        int n = word(b + 18) - 20;
        assert(n > 0 && n <= 1440 && dword(b + 58) == gack6);
        for (int i = 0; i < n; i++)
            assert(b[74 + i] == (u8)((done + i) * 11 + 5));
        done += n, gack6 += (u32)n;
        tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 16, 65535, 0, 0);
    }

    // Send 2000 bytes via IPv6 TSO with an 8-byte Destination Options extension header (TUCSS=62, HDRLEN=82).
    memset(f6, 0, 82 + 2000);
    memcpy(f6, "\2SF\0\0\2\2SF\0\0\1", 12), w(f6 + 12, 0x86dd);
    d(f6 + 14, 0x60000000u), w(f6 + 18, 8 + 20 + 2000), f6[20] = 60, f6[21] = 64;
    memcpy(f6 + 22, G_ULA6, 16), memcpy(f6 + 38, PEER6, 16);
    f6[54] = 6, f6[55] = 0; // DestOpts (8 bytes) -> TCP
    t6 = f6 + 62;
    w(t6, 41000), w(t6 + 2, sport6), d(t6 + 4, gseq6), d(t6 + 8, gack6);
    t6[12] = 0x50, t6[13] = 0x18, w(t6 + 14, 65535);
    for (int i = 0; i < 2000; i++)
        f6[82 + i] = (u8)(i * 7 + 3);
    rd(0x40f8);
    capn = 0, capon = 1;
    post((u64)62 << 32 | 14, 0x25000000, 1440 << 16 | 82 << 8);
    post(0x8000, 0x2f100000 | (82 + 2000), 0x200);
    capon = 0;
    assert(capn == 2 && rd(0x40f8) == 1);
    int elens6[2] = {1522, 642};
    for (int k = 0; k < 2; k++) {
        u8 *c = cap[k];
        assert(caplen[k] == elens6[k] && word(c + 12) == 0x86dd && c[20] == 60 && c[54] == 6);
        assert(word(c + 18) == elens6[k] - 54 && dword(c + 66) == gseq6 + (u32)(1440 * k));
        assert(!csum6(G_ULA6, PEER6, 6, c + 62, elens6[k] - 62));
    }
    gseq6 += 2000;
    for (int done = 0; done < 2000;) {
        b = payload6();
        int n = word(b + 18) - 20;
        assert(n > 0 && n <= 1440 && dword(b + 58) == gack6);
        for (int i = 0; i < n; i++)
            assert(b[74 + i] == (u8)((done + i) * 7 + 3));
        done += n, gack6 += (u32)n;
        tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 16, 65535, 0, 0);
    }
    wr(0x5008, 0), ext = 0;
    // Suspend/resume while an IPv6 TCP connection is established: resume must emit an IPv6 RST.
    {
        char spath[1024];
        Snap *s = bad_snap(spath);
        snap_clock = host_ns();
        net_save(s);
        assert(!snap_close(s));
        // Finish the live connection cleanly first.
        tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 17, 65535, 0, 0), gseq6++;
        b = payload6();
        assert(dword(b + 58) == gack6 && word(b + 18) == 24 && !memcmp(b + 74, "bye6", 4));
        gack6 += 4;
        tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 16, 65535, 0, 0);
        b = payload6();
        assert((b[67] & 1) && dword(b + 58) == gack6);
        gack6++;
        tcp6_send(G_ULA6, PEER6, 41000, sport6, gseq6, gack6, 16, 65535, 0, 0);
        pthread_join(th6, 0);
        if (stream6 >= 0) close(stream6), stream6 = -1;
        if (dg6 >= 0) close(dg6), dg6 = -1;
        if (net_test_tcp6 >= 0) close(net_test_tcp6), net_test_tcp6 = -1;
        if (net_test_udp6 >= 0) close(net_test_udp6), net_test_udp6 = -1;
        // Now load the saved snapshot and verify net_poll emits the IPv6 RST.
        {
            Snap *s2 = snap_open(spath);
            assert(s2);
            snap_clock = host_ns(), net_load(s2), assert(!snap_close(s2));
        }
        rx = rd(RX + 16), tx = rd(TX + 16);
        net_poll();
        b = next();
        assert(word(b + 12) == 0x86dd && b[20] == 6 && (b[67] & 4));
        assert(!memcmp(b + 22, PEER6, 16) && !memcmp(b + 38, G_ULA6, 16));
        // Same snapshot loaded with SF_IPV6=0 must ignore net.rst6 and net.ip6 (no IPv6 RST).
        setenv("SF_IPV6", "0", 1);
        {
            Snap *s2 = snap_open(spath);
            assert(s2);
            snap_clock = host_ns(), net_load(s2), assert(!snap_close(s2));
        }
        rx = rd(RX + 16), tx = rd(TX + 16), head = rd(RX + 16);
        net_poll();
        assert(rd(RX + 16) == head);
        unsetenv("SF_IPV6");
        // Same snapshot loaded with the legacy e1000 card must also ignore net.rst6 and net.ip6.
        u8 saved_pci[4] = {pci[0], pci[1], pci[2], pci[3]};
        pci[0] = 0x86, pci[1] = 0x80, pci[2] = 0x0e, pci[3] = 0x10;
        load_snap(spath);
        rx = rd(RX + 16), tx = rd(TX + 16), head = rd(RX + 16);
        net_poll();
        assert(rd(RX + 16) == head);
        memcpy(pci, saved_pci, 4);
        net_test_ip6_route = 0;
        net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
    }
    // Re-enable route for access rule tests (load_snap called net_reset).
    wr(0x100, rd(0x100) | 16);
    __atomic_store_n(&fake_ip6_route, 1, __ATOMIC_RELEASE);
    net_test_ip6_route = test_ip6_route_cb;
    net_test_ip6_recheck();
    b = next();
    check_ra(b, 1800, 1);

    // 7. Access rules: blocked destinations get TCP RST and unicast UDP ICMPv6 Unreachable (code 1), multicast gets none.
    const u8 blocked_addrs[][16] = {
        {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},               // ::
        {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1},               // ::1
        {0,0,0,0,0,0,0,0,0,0,0,0,1,2,3,4},               // ::/96
        {0,0,0,0,0,0,0,0,0,0,0xff,0xff,127,0,0,1},       // ::ffff:127.0.0.1
        {0,0,0,0,0,0,0,0,0xff,0xff,0,0,1,2,3,4},         // ::ffff:0:0:0/96
        {0,0x64,0xff,0x9b,0,0,0,0,0,0,0,0,127,0,0,1},    // 64:ff9b::127.0.0.1
        {0,0x64,0xff,0x9b,0,0,0,0,0,0,0,0,10,0,2,2},     // 64:ff9b::10.0.2.2
        {0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,1},         // fe80::/10
        {0xfe,0xc0,0,0,0,0,0,0,0,0,0,0,0,0,0,1},         // fec0::/10
        {0xfd,0x53,0x46,0,0,0,0,0,0,0,0,0,0,0,0,2},      // router ULA (including port 80)
        {0xfd,0x53,0x46,0,0,0,0,0,0,0,0,0,0,0,0,0x99},   // our own prefix
    };
    for (unsigned k = 0; k < sizeof blocked_addrs / 16; k++) {
        tcp6_send(G_ULA6, blocked_addrs[k], 42000 + k, 80, 100, 0, 2, 1000, 0, 0);
        b = next();
        assert(b[20] == 6 && b[67] == 0x14 && !memcmp(b + 22, blocked_addrs[k], 16));
        p = packet6(17, G_ULA6, blocked_addrs[k], 64, 12);
        w(p, 42100 + k), w(p + 2, 9999), w(p + 4, 12), memcpy(p + 8, "nope", 4);
        w(p + 6, csum6(G_ULA6, blocked_addrs[k], 17, p, 12));
        send_frame(66);
        b = next();
        assert(b[20] == 58 && b[54] == 1 && b[55] == 1); // Destination Unreachable, code 1 (admin prohibited)
    }
    // Fake host interface address injected via test hook (does not depend on the Mac it runs on) must be refused.
    {
        const u8 fake_host6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x99};
        net_test_ip6_add_host(fake_host6);
        tcp6_send(G_ULA6, fake_host6, 42140, 80, 100, 0, 2, 1000, 0, 0);
        b = next();
        assert(b[20] == 6 && b[67] == 0x14 && !memcmp(b + 22, fake_host6, 16));
        p = packet6(17, G_ULA6, fake_host6, 64, 12);
        w(p, 42141), w(p + 2, 9999), w(p + 4, 12), memcpy(p + 8, "nope", 4);
        w(p + 6, csum6(G_ULA6, fake_host6, 17, p, 12));
        send_frame(66);
        b = next();
        assert(b[20] == 58 && b[54] == 1 && b[55] == 1);
    }
    // Host's own non-link-local IPv6 interface addresses (if any) must also be refused.
    {
        struct ifaddrs *ifas = 0;
        if (getifaddrs(&ifas) == 0) {
            for (struct ifaddrs *ifa = ifas; ifa; ifa = ifa->ifa_next) {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6)
                    continue;
                const u8 *a = ((const struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr.s6_addr;
                if ((a[0] == 0xfe && (a[1] & 0xc0) == 0x80) || a[0] == 0xff)
                    continue;
                int z = 1;
                for (int i = 0; i < 12; i++)
                    if (a[i]) z = 0;
                if (z)
                    continue;
                tcp6_send(G_ULA6, a, 42150, 80, 100, 0, 2, 1000, 0, 0);
                b = next();
                assert(b[20] == 6 && b[67] == 0x14 && !memcmp(b + 22, a, 16));
                p = packet6(17, G_ULA6, a, 64, 12);
                w(p, 42151), w(p + 2, 9999), w(p + 4, 12), memcpy(p + 8, "nope", 4);
                w(p + 6, csum6(G_ULA6, a, 17, p, 12));
                send_frame(66);
                b = next();
                assert(b[20] == 58 && b[54] == 1 && b[55] == 1);
                break;
            }
            freeifaddrs(ifas);
        }
    }
    // Multicast (ff00::/8): TCP gets RST, UDP gets no ICMPv6 error (RFC 4443).
    tcp6_send(G_ULA6, ALL_NODE6, 42199, 80, 100, 0, 2, 1000, 0, 0);
    b = next();
    assert(b[20] == 6 && b[67] == 0x14 && !memcmp(b + 22, ALL_NODE6, 16));
    head = rd(RX + 16);
    p = packet6(17, G_ULA6, ALL_NODE6, 64, 12);
    w(p, 42200), w(p + 2, 9999), w(p + 4, 12);
    w(p + 6, csum6(G_ULA6, ALL_NODE6, 17, p, 12));
    send_frame(66);
    assert(rd(RX + 16) == head);

    // Route goes down: unsolicited RA with lifetime 0 (deprecation options), global TCP/UDP and IPv6 DNS fail immediately.
    __atomic_store_n(&fake_ip6_route, 0, __ATOMIC_RELEASE);
    net_test_ip6_recheck();
    b = next();
    check_ra(b, 0, 1);
    tcp6_send(G_ULA6, PEER6, 42300, 80, 100, 0, 2, 1000, 0, 0);
    b = next();
    assert(b[20] == 6 && b[67] == 0x14);
    p = packet6(17, G_ULA6, PEER6, 64, 12);
    w(p, 42301), w(p + 2, 53), w(p + 4, 12);
    w(p + 6, csum6(G_ULA6, PEER6, 17, p, 12));
    send_frame(66);
    b = next();
    assert(b[20] == 58 && b[54] == 1 && b[55] == 0); // No route to destination
    // DNS over IPv6 to our DNS address must also be refused while ip6_up == 0.
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        net_test_dns = pair[0];
        p = packet6(17, G_ULA6, DNS6, 64, 20);
        w(p, 42302), w(p + 2, 53), w(p + 4, 20);
        w(p + 6, csum6(G_ULA6, DNS6, 17, p, 20));
        send_frame(54 + 20);
        b = next();
        assert(b[20] == 58 && b[54] == 1 && b[55] == 1);
        tcp6_send(G_ULA6, DNS6, 42303, 53, 100, 0, 2, 1000, 0, 0);
        b = next();
        assert(b[20] == 6 && b[67] == 0x14);
        u8 tmp[4];
        assert(recv(pair[1], tmp, sizeof tmp, MSG_DONTWAIT) < 0);
        close(pair[0]), close(pair[1]), net_test_dns = -1;
    }

    // 8. Truncated and lying packets: must not crash, hang, or reply.
    head = rd(RX + 16);
    // Short frame (< 54 bytes)
    packet6(58, G_LL6, ALL_RTR6, 255, 8);
    send_frame(30);
    // Lying IPv6 payload length (> frame)
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    w(frame + 18, 500), p[0] = 133;
    send_frame(62);
    // Wrong IP version in 0x86dd
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    frame[14] = 0x45, p[0] = 133;
    send_frame(62);
    // ND option with length 0 (must not infinite loop!)
    p = packet6(58, G_LL6, ALL_RTR6, 255, 16);
    p[0] = 133, p[8] = 1, p[9] = 0;
    send_frame(70);
    // ND option extending past packet
    p = packet6(58, G_LL6, ALL_RTR6, 255, 16);
    p[0] = 133, p[8] = 1, p[9] = 5;
    send_frame(70);
    // ND option with odd trailing byte (off + 2 > rem)
    p = packet6(58, G_LL6, ALL_RTR6, 255, 9);
    p[0] = 133, p[8] = 1;
    send_frame(63);
    // Hop-by-hop option extending past payload
    p = packet6(0, G_ULA6, R_ULA6, 64, 8);
    p[0] = 58, p[1] = 10;
    send_frame(62);
    // Chain of more than 8 extension headers (9 Hop-by-Hop/DestOpts before Echo Request) -> dropped
    p = packet6(0, G_ULA6, R_ULA6, 64, 9 * 8 + 8);
    for (int i = 0; i < 9; i++)
        p[i * 8] = i < 8 ? 60 : 58, p[i * 8 + 1] = 0;
    p[9 * 8] = 128;
    send_frame(54 + 9 * 8 + 8);
    // Truncated NS (< 24 bytes) and RS with Hop Limit != 255
    p = packet6(58, G_LL6, R_LL6, 255, 16);
    p[0] = 135;
    send_frame(70);
    p = packet6(58, G_LL6, ALL_RTR6, 64, 8);
    p[0] = 133;
    send_frame(62);
    // Lying UDP length (< 8 and > rem)
    p = packet6(17, G_ULA6, PEER6, 64, 12);
    w(p + 4, 4);
    send_frame(66);
    p = packet6(17, G_ULA6, PEER6, 64, 12);
    w(p + 4, 100);
    send_frame(66);
    // Lying TCP data offset (< 20 and > rem)
    p = packet6(6, G_ULA6, PEER6, 64, 20);
    p[12] = 0x10;
    send_frame(74);
    p = packet6(6, G_ULA6, PEER6, 64, 20);
    p[12] = 0xf0;
    send_frame(74);
    // Bogus IPv6 TSO context (tcp < ip + 40)
    post((u64)30 << 32 | 14, 0x25000000, 1440 << 16 | 74 << 8);
    post(0x4000, 0x2f100000 | 100, 0x200);
    assert(rd(RX + 16) == head);

    // 9. SF_IPV6=0 turns all IPv6 off (RS, echo, TCP, UDP, VLAN 0x86dd, TSO, no unasked RAs, IPv4 unchanged).
    setenv("SF_IPV6", "0", 1);
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup();
    wr(0x100, rd(0x100) | 16);
    __atomic_store_n(&fake_ip6_route, 1, __ATOMIC_RELEASE);
    net_test_ip6_recheck();
    net_poll();
    head = rd(RX + 16);
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    p = packet6(58, G_ULA6, R_ULA6, 64, 12);
    p[0] = 128, w(p + 2, csum6(G_ULA6, R_ULA6, 58, p, 12));
    send_frame(66);
    tcp6_send(G_ULA6, PEER6, 43000, 80, 100, 0, 2, 1000, 0, 0);
    p = packet6(17, G_ULA6, PEER6, 64, 12);
    w(p, 43001), w(p + 2, 53), w(p + 4, 12);
    w(p + 6, csum6(G_ULA6, PEER6, 17, p, 12));
    send_frame(66);
    // VLAN-tagged 0x86dd frame must be dropped when SF_IPV6=0.
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    memmove(frame + 16, frame + 12, 50);
    w(frame + 12, 0x8100), w(frame + 14, 1);
    send_frame(66);
    // IPv6 TSO must be ignored when SF_IPV6=0.
    memset(f6, 0, 74 + 2000);
    memcpy(f6, "\2SF\0\0\2\2SF\0\0\1", 12), w(f6 + 12, 0x86dd);
    d(f6 + 14, 0x60000000u), w(f6 + 18, 20 + 2000), f6[20] = 6, f6[21] = 64;
    memcpy(f6 + 22, G_ULA6, 16), memcpy(f6 + 38, PEER6, 16);
    f6[66] = 0x50, f6[67] = 0x18;
    capn = 0, capon = 1;
    post((u64)54 << 32 | 14, 0x25000000, 1440 << 16 | 74 << 8);
    post(0x8000, 0x2f100000 | (74 + 2000), 0x200);
    capon = 0;
    assert(capn == 0);
    net_poll();
    assert(rd(RX + 16) == head);
    // IPv4 UDP TX checksum offload producing 0x0000 must remain 0x0000 (not 0xffff), and IPv4 RXCSUM unchanged.
    wr(0x5008, 0), ext = 0, wr(0x5000, 0x300);
    p = packet(17, GW, 10);
    w(p, 43010), w(p + 2, 43011), w(p + 4, 10), w(p + 6, 0);
    // Choose payload word so 1's-complement sum over pseudo + UDP is 0xffff -> ~sum == 0x0000.
    u32 ps4 = (u32)(17 + 10) + (GUEST >> 16) + (GUEST & 65535) + (GW >> 16) + (GW & 65535);
    while (ps4 > 65535) ps4 = (ps4 >> 16) + (ps4 & 65535);
    w(p + 6, (u16)ps4);
    w(p + 8, checksum(p, 8, 0));
    post((u64)40 << 40 | (u64)34 << 32, 0x22000000, 0); // DEXT=1, IP=1, TCP=0
    capn = 0, capon = 1;
    post(0x4000, 0x2b100000 | (34 + 10), 0x200);
    capon = 0;
    assert(capn == 1 && word(cap[0] + 40) == 0);
    // IPv4 echo reply still gets IPCS (0x40) on receive.
    p = packet(1, GW, 8);
    p[0] = 8, w(p + 4, 0x99), w(p + 2, checksum(p, 8, 0));
    send_frame(42);
    while (rd(RX + 16) == rx)
        wait_poll();
    assert((rxdesc_at(rx)[3] & 255) == 0x43);
    next();
    unsetenv("SF_IPV6");

    // 10. Legacy e1000 (-b, Windows XP) stays IPv4 only.
    u8 saved_id[4] = {pci[0], pci[1], pci[2], pci[3]};
    pci[0] = 0x86, pci[1] = 0x80, pci[2] = 0x0e, pci[3] = 0x10;
    net_reset(), net_config(), messages = ext = irq = 0, rx = tx = 0, rings();
    wr(0x100, rd(0x100) | 16);
    head = rd(RX + 16);
    p = packet6(58, G_LL6, ALL_RTR6, 255, 8);
    p[0] = 133, w(p + 2, csum6(G_LL6, ALL_RTR6, 58, p, 8));
    send_frame(62);
    assert(rd(RX + 16) == head);
    memcpy(pci, saved_id, 4);
    net_test_ip6_route = 0;
    memset(net_test_addr6, 0, 16);
    puts("IPv6 RS/RA, route lifetime, NS/NA/DAD, echo, options, DNS, UDP, TCP, offload/TSO, access, suspend, SF_IPV6=0 passed");
}
int main(void) {
    alarm(60);
    stream = server(SOCK_STREAM, &sport), dg = server(SOCK_DGRAM, &dport);
    if (net_test_tcp >= 0 || net_test_udp >= 0)
        fprintf(stderr, "localhost bind denied, using socket pairs for echo and forwarding\n");
    // Use the same fallback as the echo servers, only for denied protocols.
    int pair[2];
    if (net_test_tcp >= 0) {
        assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        net_test_listener = pair[0], connect_pair = pair[1], fwd_tcp = 18080;
    } else
        fwd_tcp = freeport(SOCK_STREAM);
    if (net_test_udp >= 0) {
        assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
        net_test_datagram = pair[0], udp_pair = pair[1], fwd_udp = 15353;
    } else
        fwd_udp = freeport(SOCK_DGRAM);
    char fw[96];
    snprintf(fw, sizeof fw, "tcp:%d:%d,udp:%d:%d", fwd_tcp, FWD_TCP_GUEST, fwd_udp, FWD_UDP_GUEST);
    assert(!setenv("FWD", fw, 1));
    pthread_t th;
    assert(!pthread_create(&th, 0, echo, 0));
    pc_lock();
    pci[4] = 6, net_test_addr = PEER;
    net_init(&cpu, pci, 20), net_reset(), setup(), local(), filters(), vlan(), rxdesc(), throttle(), dns(), dns_failover(), datagrams(), flood(), short_tcp(), offload(), connection(), webdav(), roundtrip(), linkstate(), hostile(), old_card(), net_reset(), messages = ext = irq = 0, rx = tx = 0, setup(), forwarded();
    net_reset(), messages = ext = irq = 0, rx = tx = 0, setup(), loss_tests();
    ipv6_tests();
    net_reset();
    {
        u64 v = 0;
        assert(net_mmio_fast(0, 0x08, &v, 4, 0) && (v & 2)); // STATUS read is fast
        // ICR read and interrupt-mutating BAR0/BAR3 writes must take slow path and leave state untouched
        wr(0xc8, 4); // raise ICR bit 2
        assert(!net_mmio_fast(0, 0xc0, &v, 4, 0)); // ICR read misses (does not clear ICR)
        assert((rd(0xc8) & 4) != 0); // ICR bit 2 still set (ICS reads ICR without clearing)
        v = 4;
        assert(!net_mmio_fast(0, 0xc0, &v, 4, 1)); // ICR write misses
        assert(!net_mmio_fast(0, 0xc8, &v, 4, 1)); // ICS write misses
        v = 0x100004;
        assert(!net_mmio_fast(0, 0xd0, &v, 4, 1)); // IMS write misses
        assert(net_mmio_fast(0, 0xd0, &v, 4, 0) && v == 0); // IMS read is fast and untouched
        v = 4;
        assert(!net_mmio_fast(0, 0xd8, &v, 4, 1)); // IMC write misses
        assert(!net_mmio_fast(0, 0xe4, &v, 4, 1)); // IVAR write misses
        assert(!net_mmio_fast(0, 0x20, &v, 4, 1)); // MDIC write misses
        // RDT q0 and q1 writes are fast when not stalled, slow when stalled
        v = 7;
        assert(net_mmio_fast(0, RX + 24, &v, 4, 1));
        assert(net_mmio_fast(0, RX + 24, &v, 4, 0) && v == 7);
        v = 9;
        assert(net_mmio_fast(0, RX + 256 + 24, &v, 4, 1));
        assert(net_mmio_fast(0, RX + 256 + 24, &v, 4, 0) && v == 9);
        net_test_set_stalled(1);
        v = 11;
        assert(!net_mmio_fast(0, RX + 24, &v, 4, 1));
        assert(net_mmio_fast(0, RX + 24, &v, 4, 0) && v == 7);
        assert(!net_mmio_fast(0, RX + 256 + 24, &v, 4, 1));
        assert(net_mmio_fast(0, RX + 256 + 24, &v, 4, 0) && v == 9);
        net_test_set_stalled(0);
        // BAR3 MSI-X reads are fast, writes take slow path
        v = 0x12345678u;
        assert(!net_mmio_fast(3, 0, &v, 4, 1));
        assert(net_mmio_fast(3, 0, &v, 4, 0) && v == 0);
        assert(net_mmio_fast(3, 0x2000, &v, 4, 0));
        // CTRL, CTRL_DUP, TCTL, TDT q0/q1 writes miss and leave state untouched
        v = 1u << 26;
        assert(!net_mmio_fast(0, 0x00, &v, 4, 1));
        assert(!net_mmio_fast(0, 0x04, &v, 4, 1));
        v = 2;
        assert(!net_mmio_fast(0, 0x400, &v, 4, 1));
        v = 3;
        assert(!net_mmio_fast(0, TX + 24, &v, 4, 1));
        assert(net_mmio_fast(0, TX + 24, &v, 4, 0) && v == 0);
        assert(!net_mmio_fast(0, TX + 256 + 24, &v, 4, 1));
        assert(net_mmio_fast(0, TX + 256 + 24, &v, 4, 0) && v == 0);
        // Multi-byte spanning blacklisted regs, unaligned spanning accesses, and high-bit u32 offsets miss
        v = 0x1122334455667788ull;
        assert(!net_mmio_fast(0, 0xcc, &v, 8, 1)); // spans 0xcc + 0xd0 (IMS)
        assert(!net_mmio_fast(0, 0xbc, &v, 8, 0)); // spans 0xbc + 0xc0 (ICR)
        assert(!net_mmio_fast(0, 0x0a, &v, 4, 0)); // unaligned spanning two dwords
        assert(!net_mmio_fast(0, 0x80000000u, &v, 4, 1)); // u32 narrowing check
        assert(!net_mmio_fast(1, 0, &v, 4, 0)); // unknown BAR misses
    }
    wr(0xd0, 4), wr(0xc8, 4);
    assert(irq && !rd(RX + 16));
    net_reset();
    assert(!irq);
    pc_unlock(), net_stop();
    pthread_join(th, 0);
    close(stream), close(dg);
    if (connect_pair >= 0) close(connect_pair);
    puts("82574L filters/VLAN/RX-descriptors/ITR-EITR/MSI-X/offload/TSO, DHCP, ARP, ICMP, DNS, UDP, TCP echo and port forwarding passed");
}
