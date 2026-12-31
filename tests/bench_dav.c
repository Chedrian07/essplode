// SPDX-License-Identifier: GPL-3.0-only
// make bench_dav. GET and PUT a file through net.c and dav.c from a fake guest.
#include "../src/net.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { RX = 0x2800, TX = 0x3800, RX_DESC = 0x1000, TX_DESC = 0x8000, RXBUF = 0x100000, TXBUF = 0x400000, RXBUF_SZ = 2048 };
enum { NR = 1024, TXN = 256, BLOCK = 1 << 20, GUEST = 0x0a00020f, GW = 0x0a000202 };
#define RAM_SIZE (8u << 20)
#define SEC 1000000000ull

static u8 *ram, *pattern, pci[256];
static CPU cpu;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int kicked, irq_level;
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);

void pc_lock(void) { pthread_mutex_lock(&lock); }
void pc_unlock(void) { pthread_mutex_unlock(&lock); }
void pc_kick(void) { kicked = 1, pthread_cond_signal(&cond); }
void pc_irq(int n, int level) { assert(n == 20); irq_level = level; }
void pc_msi(u64 a, u32 v) { (void)a, (void)v; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
void net_test_output(const u8 *b, int n) { (void)b, (void)n; }

static u32 rd(int r) { u32 v; net_mmio(0, r, &v, 4, 0); return v; }
static void wr(int r, u32 v) { net_mmio(0, r, &v, 4, 1); }
static u16 word(const u8 *p) { return p[0] << 8 | p[1]; }
static u32 dword(const u8 *p) { return (u32)word(p) << 16 | word(p + 2); }
static void w(u8 *p, u16 v) { p[0] = v >> 8, p[1] = v; }
static void d(u8 *p, u32 v) { w(p, v >> 16), w(p + 2, v); }

typedef struct {
    u64 wall, wait_wait, netpoll, txtrigger, build, guest;
    u64 waits, timeouts, wait_max;
    u64 tx_kicks, tx_frames, tx_data_frames, tx_data_bytes, tx_ack_frames;
    u64 rx_frames, rx_data_frames, rx_data_bytes, rx_ack_frames;
    int rx_min, rx_max, tx_batch_max;
} Prof;
static Prof prof;
static int mss = 1460, tx_batch = 64, ack_every = 2;
static u32 guest_win = 256 << 10;
static int guest_shift = 8;
static u64 phase_size;

static u32 rx_cons, tx_next;
static int established, resp_hdr_done, phase_done, phase_put;
static u32 snd_isn, snd_una, snd_nxt, snd_wnd = 65535;
static u32 rcv_nxt, server_isn, server_shift, server_mss = 1460;
static int pending_ack;
static char resp_hb[4096];
static int resp_hblen, resp_status;
static long long resp_clen;
static u64 body_got;
static char *out_hdr;
static int out_hlen;
static u64 out_body;

static u16 csum(const u8 *p, int n, u32 s) {
    for (int i = 0; i < n; i++)
        s += p[i] << (i & 1 ? 0 : 8);
    while (s > 65535)
        s = (s >> 16) + (s & 65535);
    return (u16)~s;
}

static void setup_nic(void) {
    for (u32 i = 0; i < NR; i++)
        *(u64 *)(ram + RX_DESC + i * 16) = RXBUF + i * RXBUF_SZ;
    rx_cons = tx_next = 0;
    wr(RX, RX_DESC), wr(RX + 8, NR * 16), wr(RX + 24, NR - 1);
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
    w(t, 40000), w(t + 2, 80), d(t + 4, seq), d(t + 8, ack);
    t[12] = (u8)((20 + opt) / 4 << 4), t[13] = (u8)flags, w(t + 14, (u16)win);
    if (opt == 8) {
        d(t + 20, 0x02040000 | (mss & 0xffff));
        d(t + 24, 0x01030300 | (guest_shift & 255));
    }
    return t;
}

static void build_desc(u32 idx, u32 len, int last) {
    u32 *dsc = (void *)(ram + TX_DESC + idx * 16);
    u64 addr = TXBUF + idx * RXBUF_SZ;
    memcpy(dsc, &addr, 8);
    dsc[2] = 0x03000000u | (u32)len | (last ? 0x08000000u : 0);
    dsc[3] = 0;
}

static void trigger_tx(u32 tail) {
    u64 t0 = host_ns();
    wr(TX + 24, tail);
    prof.txtrigger += host_ns() - t0;
    prof.tx_kicks++;
}

static void send_ack(void) {
    u64 t0 = host_ns();
    u32 idx = tx_next;
    u8 *b = tx_frame(idx);
    make_tcp(b, 0x10, snd_nxt, rcv_nxt, (int)(guest_win >> guest_shift), 0, 0);
    build_desc(idx, 54, 1);
    tx_next = (tx_next + 1) % TXN;
    prof.tx_frames++, prof.tx_ack_frames++;
    prof.build += host_ns() - t0;
    pending_ack = 0;
    trigger_tx(tx_next);
}

static void send_syn(void) {
    u64 t0 = host_ns();
    snd_isn = 0x12345678u;
    snd_una = snd_nxt = snd_isn + 1;
    u32 idx = tx_next;
    u8 *b = tx_frame(idx);
    make_tcp(b, 0x02, snd_isn, 0, 65535, 8, 0);
    build_desc(idx, 62, 1);
    tx_next = (tx_next + 1) % TXN;
    prof.tx_frames++;
    prof.build += host_ns() - t0;
    trigger_tx(tx_next);
}

static void fill_out(u64 off, u8 *dst, int n) {
    if (off < (u64)out_hlen) {
        int k = out_hlen - (int)off;
        if (k > n) k = n;
        memcpy(dst, out_hdr + off, (size_t)k);
        dst += k, off += k, n -= k;
    }
    while (n > 0) {
        size_t po = (size_t)((off - (u64)out_hlen) & (BLOCK - 1));
        int k = BLOCK - (int)po;
        if (k > n) k = n;
        memcpy(dst, pattern + po, (size_t)k);
        dst += k, off += (u64)k, n -= k;
    }
}

static int send_data(void) {
    u64 total = (u64)out_hlen + out_body;
    u32 first = snd_isn + 1;
    u64 off = snd_nxt - first;
    if (off >= total)
        return 0;
    u64 wend = (u64)snd_una + snd_wnd;
    if (wend <= snd_nxt)
        return 0;
    u64 avail = wend - snd_nxt;
    if (avail > total - off)
        avail = total - off;
    if (!avail)
        return 0;
    u64 t0 = host_ns();
    u32 start = tx_next, nseg = 0;
    int seg = mss < (int)server_mss ? mss : (int)server_mss;
    while (avail > 0 && (int)nseg < tx_batch) {
        int len = seg;
        if ((u64)len > avail) len = (int)avail;
        if ((u64)len > total - off) len = (int)(total - off);
        if (len <= 0) break;
        u32 idx = tx_next;
        u8 *b = tx_frame(idx);
        u8 *t = make_tcp(b, 0x18, snd_nxt, rcv_nxt, (int)(guest_win >> guest_shift), 0, len);
        fill_out(off, t + 20, len);
        build_desc(idx, (u32)(54 + len), 0);
        tx_next = (tx_next + 1) % TXN;
        snd_nxt += (u32)len, off += (u64)len, avail -= (u64)len;
        nseg++;
        prof.tx_data_frames++, prof.tx_data_bytes += (u64)len;
        prof.tx_frames++;
    }
    ((u32 *)(ram + TX_DESC + ((start + nseg - 1) % TXN) * 16))[2] |= 0x08000000u;
    if (nseg > (u32)prof.tx_batch_max) prof.tx_batch_max = (int)nseg;
    prof.build += host_ns() - t0;
    trigger_tx(tx_next);
    return 1;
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

static void feed_response(const u8 *p, int n) {
    while (n > 0) {
        if (!resp_hdr_done) {
            int c = *p++;
            n--;
            if (resp_hblen + 1 >= (int)sizeof resp_hb) assert(0);
            resp_hb[resp_hblen++] = (char)c;
            if (resp_hblen >= 4 && !memcmp(resp_hb + resp_hblen - 4, "\r\n\r\n", 4)) {
                resp_hb[resp_hblen] = 0;
                resp_hdr_done = 1;
                char *sp = strchr(resp_hb, ' ');
                resp_status = sp ? atoi(sp + 1) : 0;
                char *cl = strcasestr(resp_hb, "Content-Length:");
                resp_clen = cl ? atoll(cl + 15) : 0;
                if (phase_put) {
                    assert(resp_status == 201 || resp_status == 204 || resp_status == 200);
                    phase_done = 1;
                } else {
                    assert(resp_status == 200);
                    assert(resp_clen == (long long)phase_size);
                }
            }
        } else {
            int k = n;
            if (!phase_put && body_got + (u64)k > (u64)resp_clen)
                k = (int)((u64)resp_clen - body_got);
            if (k > 0) {
                assert(verify_body(p, k));
                p += k, n -= k;
            }
            if (!phase_put && body_got == (u64)resp_clen)
                phase_done = 1;
            if (k <= 0 && n > 0)
                n = 0;
        }
    }
}

static void handle_tcp(const u8 *b, int len) {
    if (len < 14 + 20 + 20 || word(b + 12) != 0x800) return;
    const u8 *ip = b + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 6) return;
    int ihl = (ip[0] & 15) * 4, iplen = word(ip + 2);
    if (iplen > len - 14 || ihl < 20) return;
    const u8 *t = ip + ihl;
    int th = (t[12] >> 4) * 4;
    if (th < 20 || ihl + th > iplen) return;
    int flags = t[13], plen = iplen - ihl - th;
    u32 seq = dword(t + 4), ack = dword(t + 8);
    int win = word(t + 14);
    if ((flags & 0x12) == 0x12 && !established) {
        server_isn = seq;
        rcv_nxt = seq + 1;
        for (int i = 20; i + 1 < th;) {
            int kind = t[i++];
            if (kind == 0) break;
            if (kind == 1) continue;
            int olen = t[i++];
            if (olen < 2 || i + olen - 2 > th - 20 + 20) break;
            if (kind == 2 && olen == 4 && i + 1 < th) server_mss = word(t + i);
            if (kind == 3 && olen == 3) server_shift = t[i];
            i += olen - 2;
        }
        if (server_mss > (u32)mss) server_mss = (u32)mss;
        snd_una = snd_nxt = snd_isn + 1;
        snd_wnd = 65535u << server_shift;
        established = 1;
        send_ack();
        return;
    }
    if (!established) return;
    if (flags & 0x10) {
        if ((s32)(ack - snd_una) > 0 && (s32)(ack - snd_nxt) <= 0)
            snd_una = ack;
        if (plen >= 0)
            snd_wnd = (u32)win << server_shift;
    }
    if (plen <= 0) {
        prof.rx_ack_frames++;
        return;
    }
    prof.rx_data_frames++;
    prof.rx_data_bytes += (u64)plen;
    if (plen < prof.rx_min) prof.rx_min = plen;
    if (plen > prof.rx_max) prof.rx_max = plen;
    if ((s32)(seq - rcv_nxt) < 0) {
        int skip = (int)(rcv_nxt - seq);
        if (skip >= plen) return;
        t += skip, plen -= skip;
    } else if (seq != rcv_nxt)
        return;
    const u8 *p = t + th;
    rcv_nxt += (u32)plen;
    feed_response(p, plen);
    pending_ack++;
    if (pending_ack >= ack_every || (flags & 8) || phase_done)
        send_ack();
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
            prof.rx_frames++;
            handle_tcp(ram + addr, len);
            done++;
        }
        rx_cons = (rx_cons + 1) % NR;
        last = (int)idx;
        if ((done & 31) == 0 && last >= 0)
            wr(RX + 24, (u32)last);
        head = rd(RX + 16);
    }
    if (last >= 0)
        wr(RX + 24, (u32)last);
    if (pending_ack && !phase_done)
        send_ack();
    return done;
}

static void wait_poll(void) {
    u64 t0 = host_ns();
    if (!kicked) {
        struct timespec ts = {5, 0};
        int rc = pthread_cond_timedwait_relative_np(&cond, &lock, &ts);
        if (rc != 0) {
            prof.timeouts++;
            fprintf(stderr, "bench_dav: network worker timeout\n");
            exit(1);
        }
    }
    kicked = 0;
    u64 t1 = host_ns();
    net_poll();
    u64 t2 = host_ns();
    if (t1 - t0 > prof.wait_max) prof.wait_max = t1 - t0;
    prof.wait_wait += t1 - t0;
    prof.netpoll += t2 - t1;
    prof.waits++;
}

static void reset_prof(void) { memset(&prof, 0, sizeof prof); prof.rx_min = 1 << 30; }

static void run_phase(int put) {
    phase_put = put;
    established = resp_hdr_done = phase_done = pending_ack = 0;
    resp_hblen = resp_status = 0;
    resp_clen = 0;
    body_got = 0;
    server_shift = 0;
    pending_ack = 0;
    char put_hdr[256];
    if (put) {
        snprintf(put_hdr, sizeof put_hdr,
                 "PUT /put.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nContent-Length: %llu\r\nConnection: keep-alive\r\n\r\n",
                 (unsigned long long)phase_size);
        out_hdr = put_hdr, out_hlen = (int)strlen(put_hdr), out_body = phase_size;
    } else {
        out_hdr = (char *)"GET /get.bin HTTP/1.1\r\nHost: 10.0.2.2\r\nConnection: keep-alive\r\n\r\n";
        out_hlen = (int)strlen(out_hdr), out_body = 0;
    }
    reset_prof();
    setup_nic();
    u64 ru0t = host_ns();
    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);
    send_syn();
    while (!phase_done) {
        int progress = drain_rx();
        if (established && !phase_done)
            progress += send_data();
        if (phase_done) break;
        if (!progress)
            wait_poll();
    }
    u64 wall = host_ns() - ru0t;
    getrusage(RUSAGE_SELF, &ru1);
    prof.wall = wall;
    prof.guest = wall > prof.wait_wait + prof.netpoll + prof.txtrigger + prof.build
                   ? wall - prof.wait_wait - prof.netpoll - prof.txtrigger - prof.build : 0;
    double mb = (double)phase_size / (1024.0 * 1024.0);
    double sec = (double)wall / 1e9;
    double cpu_u = (double)(ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) +
                   (double)(ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e6;
    double cpu_s = (double)(ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) +
                   (double)(ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1e6;
    printf("%s %llu MiB: %.3f s, %.1f MiB/s (status %d, body %llu)\n",
           put ? "PUT" : "GET", (unsigned long long)(phase_size >> 20), sec, mb / sec,
           resp_status, (unsigned long long)body_got);
    printf("  wall: wait %.3f net_poll %.3f tx_tail %.3f tx_build %.3f guest_rx %.3f\n",
           prof.wait_wait / 1e9, prof.netpoll / 1e9, prof.txtrigger / 1e9,
           prof.build / 1e9, prof.guest / 1e9);
    printf("  cpu: user %.3f sys %.3f  ctx: vol %ld invol %ld  (waits %llu, timeouts %llu)\n",
           cpu_u, cpu_s, ru1.ru_nvcsw - ru0.ru_nvcsw, ru1.ru_nivcsw - ru0.ru_nivcsw,
           (unsigned long long)prof.waits, (unsigned long long)prof.timeouts);
    printf("  tcp: mss %d, guest win %u (field %u<<%d), srv win %u<<%u, ack/%d, batch/%d (max %d)\n",
           mss, guest_win, guest_win >> guest_shift, guest_shift,
           65535u, server_shift, ack_every, tx_batch, prof.tx_batch_max);
    u64 tx_avg = prof.tx_data_frames ? prof.tx_data_bytes / prof.tx_data_frames : 0;
    u64 rx_avg = prof.rx_data_frames ? prof.rx_data_bytes / prof.rx_data_frames : 0;
    printf("  packets: tx %llu (data %llu, %llu bytes, avg %llu; ack %llu; %llu kicks)  rx %llu (data %llu, %llu bytes, avg %llu; ack %llu; seg %d..%d)\n",
           (unsigned long long)prof.tx_frames, (unsigned long long)prof.tx_data_frames,
           (unsigned long long)prof.tx_data_bytes, (unsigned long long)tx_avg,
           (unsigned long long)prof.tx_ack_frames, (unsigned long long)prof.tx_kicks,
           (unsigned long long)prof.rx_frames, (unsigned long long)prof.rx_data_frames,
           (unsigned long long)prof.rx_data_bytes, (unsigned long long)rx_avg,
           (unsigned long long)prof.rx_ack_frames, prof.rx_min == (1 << 30) ? 0 : prof.rx_min,
           prof.rx_max);
    printf("  poll: avg wait %.2f us, max %.1f us, %.1f KiB/wait; net+tail per frame %.0f ns; host copies/byte ~%d\n",
           prof.waits ? (double)prof.wait_wait / (double)prof.waits / 1e3 : 0.0,
           prof.wait_max / 1e3,
           prof.waits ? (double)phase_size / 1024.0 / (double)prof.waits : 0.0,
           prof.rx_frames + prof.tx_frames
               ? (double)(prof.netpoll + prof.txtrigger) / (double)(prof.rx_frames + prof.tx_frames) : 0.0,
           put ? 5 : 4);
}

static int write_all(int fd, const u8 *p, size_t n) {
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k <= 0) return -1;
        p += k, n -= (size_t)k;
    }
    return 0;
}

static void make_source(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    assert(fd >= 0);
    for (u64 left = phase_size; left;) {
        size_t n = left < BLOCK ? (size_t)left : BLOCK;
        assert(!write_all(fd, pattern, n));
        left -= n;
    }
    assert(!close(fd));
}

static void verify_put(const char *path) {
    struct stat st;
    assert(!stat(path, &st) && (u64)st.st_size == phase_size);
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
    assert(got == phase_size);
    printf("PUT file verified: %llu bytes\n", (unsigned long long)got);
}

int main(int argc, char **argv) {
    alarm(900);
    phase_size = 50ull << 20;
    if (argc > 1 && atoi(argv[1]) > 0) phase_size = (u64)atoi(argv[1]) << 20;
    const char *e;
    if ((e = getenv("BENCH_WINDOW"))) {
        guest_win = (u32)strtoul(e, 0, 0);
        if (guest_win < 256) guest_win = 256;
    }
    if ((e = getenv("BENCH_MSS")) && atoi(e) >= 64 && atoi(e) <= 1460) mss = atoi(e);
    if ((e = getenv("BENCH_BATCH")) && atoi(e) >= 1 && atoi(e) <= TXN) tx_batch = atoi(e);
    if ((e = getenv("BENCH_ACK")) && atoi(e) >= 1 && atoi(e) <= 64) ack_every = atoi(e);
    pattern = malloc(BLOCK), ram = calloc(1, RAM_SIZE);
    assert(pattern && ram);
    for (int i = 0; i < BLOCK; i++)
        pattern[i] = (u8)(i * 131 + 7);
    cpu.ram = ram, cpu.ramsize = RAM_SIZE;
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char base[512], getpath[1200], putpath[1200];
    snprintf(base, sizeof base, "%ssfbench-XXXXXX", tmp);
    assert(mkdtemp(base));
    snprintf(getpath, sizeof getpath, "%s/get.bin", base);
    snprintf(putpath, sizeof putpath, "%s/put.bin", base);
    make_source(getpath);
    setenv("SHARE", base, 1);
    pc_lock();
    pci[4] = 6, net_test_addr = 0xc0000201;
    net_init(&cpu, pci, 20), net_reset();
    run_phase(0);
    net_reset();
    run_phase(1);
    net_reset();
    pc_unlock();
    net_stop();
    verify_put(putpath);
    unlink(getpath), unlink(putpath), rmdir(base);
    return 0;
}
