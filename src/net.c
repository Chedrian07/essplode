// SPDX-License-Identifier: GPL-3.0-only
// Intel 82574L and an IPv4/IPv6 router for one guest.
#include "net.h"
#include "dav.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

static int min(int a, int b) { return a < b ? a : b; }
static u16 le16(const void *p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 le32(const void *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 le64(const void *p) { u64 v; memcpy(&v, p, 8); return v; }
static u16 get16(const void *p) { return ntohs(le16(p)); }
static u32 get32(const void *p) { return ntohl(le32(p)); }
static void put16(void *p, u16 v) { v = htons(v); memcpy(p, &v, 2); }
static void put32(void *p, u32 v) { v = htonl(v); memcpy(p, &v, 4); }
static u32 sum(u32 s, const u8 *p, int n) {
    for (; n >= 2; n -= 2, p += 2)
        s += get16(p);
    return n ? s + (*p << 8) : s;
}
static u16 check(u32 s) {
    while (s >> 16)
        s = (s & 65535) + (s >> 16);
    return ~s;
}

static CPU *cpu;
static u8 *pci;
static int gsi;
static void wake(void);
static void route(u8 *p, int n);
static void disconnect(void);
static void resume_rx(void);
static void ip6_reset(void);
static void ip6_link_up(void);
static int stalled, link_up = 1;
static int ip6_disabled;
static int e1000(void);
static int ip6_on(void) { return !e1000() && !ip6_disabled; }
static const u8 mac[6] = {2, 0x53, 0x46, 0, 0, 1}, router[6] = {2, 0x53, 0x46, 0, 0, 2};
static u8 client[6];
static const u8 broadcast[6] = {255, 255, 255, 255, 255, 255};
u64 net_stats[NS_NSTAT];
#define NS(k) net_stats[k]++

/* ---- registers and interrupts ---- */
enum { CTRL = 0, NIC_STATUS = 8, EECD = 0x10, EERD = 0x14, EXT = 0x18, MDIC = 0x20,
       ICR = 0xc0, ITR = 0xc4, ICS = 0xc8, IMS = 0xd0, IMC = 0xd8, EIAC = 0xdc, IAM = 0xe0, IVAR = 0xe4, EITR = 0xe8,
       RCTL = 0x100, TCTL = 0x400, RX = 0x2800, TX = 0x3800, LEN = 8, HEAD = 0x10, TAIL = 0x18,
       RXCSUM = 0x5000, RFCTL = 0x5008, MTA = 0x5200, RAL = 0x5400 };
static u32 reg[NET_REGS / 4], index_reg, table[5][4], pending, signaled;
#define R(r) reg[(r) / 4]
static u64 next_irq[5], irq_due;
static int line, mode;
static u16 nvm[1024], phy[32], pages[128][16];
static u32 spi, bits;
/* NIC=82573: an 82573L, the 82574L's predecessor, for Windows Vista, which has a driver for it but not for the 82574L.
   Same rings and registers as far as the guest uses them; it has no MSI-X and another PHY. */
int net_82573(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("NIC");
        on = e && !strcmp(e, "82573");
    }
    return on;
}
/* An 82540EM (PCI ID 8086:100E), their ancestor, for 64-bit Windows XP, whose disc has a driver for it. q35.c decides, by the PCI ID.
   One queue, a plain interrupt line, another PHY, and an EEPROM of 64 words behind a Microwire bus. */
static int e1000(void) { return pci[2] == 0x0e && pci[3] == 0x10; }
static void eecd(u32 v) {
    u32 old = R(EECD);
    R(EECD) = (old & ~0xf7u) | (v & 0x77) | ((v & 64) << 1);
    if (e1000()) { // the start bit, the operation (2 is a read) and 6 address bits, then a 0 and the words, all high bit first
        if (!(v & 2))
            bits = spi = 0;
        else if ((v & 1) && !(old & 1)) {
            R(EECD) &= ~8u;
            if (bits < 9) {
                spi = spi << 1 | (v >> 2 & 1);
                bits += spi != 0; // zeros before the start bit do not count
            } else if (spi >> 6 == 6) {
                R(EECD) |= (nvm[(spi + (bits - 9) / 16) & 63] >> (15 - (bits - 9) % 16) & 1) << 3;
                bits = bits == 9 + 64 * 16 - 1 ? 9 : bits + 1;
            }
        }
        return;
    }
    if ((v & 66) != 64)
        bits = spi = 0;
    else if ((v & 1) && !(old & 1)) {
        R(EECD) &= ~8u;
        if (bits < 24)
            spi = spi << 1 | (v >> 2 & 1);
        else if ((spi >> 16) == 3) {
            u8 data = ((u8 *)nvm)[(spi + (bits - 24) / 8) & 2047];
            R(EECD) |= (data >> (7 - (bits & 7)) & 1) << 3;
        }
        bits++;
    }
}
static int master(void) { return (pci[4] & 4) && (e1000() || !(R(CTRL) & 4)); }

static void interrupts(void) {
    u32 active = R(ICR) & R(IMS);
    u64 now = host_ns(), due = 0;
    int on = 0;
    if (mode == 2) {
        u32 vec[5] = {0};
        for (int k = 0; k < 5; k++) {
            int a = R(IVAR) >> (4 * k) & 15;
            if (a >= 8 && a < 13)
                vec[a - 8] |= active & (1u << (20 + k));
        }
        for (int k = 0; k < 5; k++) {
            u32 bit = 1 << k, *t = table[k];
            if (!vec[k])
                signaled &= ~bit;
            if ((!vec[k] || (signaled & bit)) && !(pending & bit))
                continue;
            if ((pci[0xa3] & 0x40) || (t[3] & 1)) {
                pending |= bit;
                continue;
            }
            if (now < next_irq[k]) {
                if (!due || next_irq[k] < due)
                    due = next_irq[k];
                continue;
            }
            pc_msi(t[0] | (u64)t[1] << 32, t[2]);
            pending &= ~bit;
            u32 clear = vec[k] & R(EIAC);
            R(ICR) &= ~clear;
            R(IMS) &= ~(R(EXT) & (1 << 24) ? vec[k] & R(IAM) : clear);
            if (vec[k] & R(ICR) & R(IMS))
                signaled |= bit;
            next_irq[k] = now + (R(EITR + 4 * k) & 65535) * 256;
        }
    } else if (!active)
        signaled = 0;
    else if (signaled || now >= next_irq[0]) {
        if (!mode)
            on = !(pci[5] & 4);
        else if (!signaled)
            pc_msi(le64(pci + 0x84), le16(pci + 0x8c));
        if (!signaled)
            next_irq[0] = now + (R(ITR) & 65535) * 256;
        signaled = 1;
    } else
        due = next_irq[0];
    if (line != on)
        pc_irq(gsi, line = on);
    pci[6] = (pci[6] & ~8) | (on << 3);
    if (due && (!irq_due || due < irq_due))
        wake();
    irq_due = due;
}
static void cause(u32 bits) {
    if (bits & 0x70244)
        bits |= 1 << 24;
    R(ICR) |= bits & (e1000() ? 0x1ffff : 0x1ffffff);
    if (R(ICR) & R(IMS))
        interrupts();
}
static void ack(u32 bits) {
    if ((R(EXT) & (1 << 27)) && (R(ICR) & R(IMS)))
        R(IMS) &= ~R(IAM);
    R(ICR) &= ~bits;
    interrupts();
}
void net_config(void) {
    int m = e1000() ? 0 : pci[0xa3] & 128 ? 2 : pci[0x82] & 1;
    if (mode != m)
        mode = m, signaled = 0;
    interrupts();
}
static void mdic(u32 v) {
    int r = v >> 16 & 31, page = e1000() ? 0 : phy[22] & 127;
    u16 *p = r < 16 || r == 22 || !page ? phy + r : &pages[page][r - 16];
    if ((v >> 21 & 31) != 1)
        v |= 1 << 30;
    else if (v & (1 << 27))
        v = (v & ~65535u) | *p;
    else if (v & (1 << 26)) {
        if (!r)
            phy[0] = v & ~0x8200;
        else if (r == 4 || r == 9 || (r >= 16 && (page || r != 17)))
            *p = v;
    }
    R(MDIC) = v | 1 << 28;
    if (v & (1 << 29))
        cause(512);
}

/* ---- DMA rings ---- */
static int valid(u64 a, u32 n) {
    return n > 0 && is_mem(cpu, a) && ((a < cpu->ramsize && n <= cpu->ramsize - a) ||
        (a - (1ull << 32) < cpu->hi_size && n <= cpu->hi_size - (a - (1ull << 32))));
}
static void write_ram(u64 a, const u8 *p, int n) {
    while (n) {
        int k = min(n, 4096 - (a & 4095));
        ram_write(cpu, a, p, k);
        a += k, p += k, n -= k;
    }
}
static u64 base(int r) { return (R(r) & ~15u) | (u64)R(r + 4) << 32; }
static u32 available(int r) {
    u32 count = R(r + LEN) / 16, head = R(r + HEAD), tail = R(r + TAIL);
    return head >= count || tail >= count ? 0 : (tail + count - head) % count;
}
static void advance(int r) {
    if (++R(r + HEAD) == R(r + LEN) / 16)
        R(r + HEAD) = 0;
}
static void add64(int r, u32 n) {
    if ((R(r) += n) < n)
        R(r + 4)++;
}
static void count_frame(const u8 *p, int n, int tx) {
    int bucket = n <= 64 ? 0 : n <= 127 ? 1 : n <= 255 ? 2 : n <= 511 ? 3 : n <= 1023 ? 4 : 5;
    R((tx ? 0x40d8 : 0x405c) + bucket * 4)++;
    R(tx ? 0x4080 : 0x4074)++, R(tx ? 0x40d4 : 0x40d0)++;
    if (!memcmp(p, broadcast, 6))
        R(tx ? 0x40f4 : 0x4078)++;
    else if (*p & 1)
        R(tx ? 0x40f0 : 0x407c)++;
    add64(tx ? 0x4090 : 0x4088, n), add64(tx ? 0x40c8 : 0x40c0, n);
}
static int accept_mac(const u8 *p) {
    if (!memcmp(p, broadcast, 6))
        return R(RCTL) & 0x8000;
    if (R(RCTL) & (*p & 1 ? 16 : 8))
        return 1;
    for (int r = RAL; r < RAL + 16 * 8; r += 8)
        if ((R(r + 4) >> 31) && !memcmp(&R(r), p, 6))
            return 1;
    int i = le16(p + 4) >> (int[]){4, 3, 2, 0}[R(RCTL) >> 12 & 3] & 4095;
    return (*p & 1) && (R(MTA + (i >> 5) * 4) >> (i & 31) & 1);
}
static u32 crc(u32 c, const u8 *p, int n) {
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = (c >> 1) ^ (c & 1 ? 0xedb88320 : 0);
    }
    return c;
}
static int rss(const u8 *h, u64 *info) {
    u32 mrqc = R(0x5818);
    if ((mrqc & 3) != 1 || !(R(RXCSUM) & 0x2000) || get16(h + 12) != 0x800)
        return 0;
    int tcp = h[23] == 6 && !(get16(h + 20) & 0x3fff) && (mrqc & 0x10000);
    if (!tcp && !(mrqc & 0x20000))
        return 0;
    const u8 *key = (u8 *)&R(0x5c80);
    u32 hash = 0, mask = get32(key);
    for (int i = 0; i < (tcp ? 96 : 64); i++) {
        if (h[26 + i / 8] & (128 >> (i & 7)))
            hash ^= mask;
        mask = mask << 1 | (key[4 + i / 8] >> (7 - (i & 7)) & 1);
    }
    int q = ((u8 *)&R(0x5c00))[hash & 127] >> 7;
    *info = (u64)hash << 32 | q << 8 | (tcp ? 1 : 2);
    return q;
}
// Keep the payload in the socket read buffer right up to DMA.
static int receive(const u8 *h, int hn, const u8 *p, int n) {
    if (!link_up || !(R(RCTL) & 2) || !master() || !accept_mac(h))
        return 0;
    int ext = !e1000() && R(RFCTL) & 0x8000, size = 2048 >> (R(RCTL) >> 16 & 3);
    u64 info = 0;
    int q = ext ? rss(h, &info) : 0, r = RX + q * 256;
    if (R(RCTL) & 1 << 25)
        size *= 16;
    u8 pad[64] = {0};
    int z = hn + n < 60 ? 60 - hn - n : 0, total = hn + n + z + 4;
    if (!(R(RCTL) & 1 << 26)) {
        u32 fcs = ~crc(crc(crc(~0u, h, hn), p, n), pad, z);
        memcpy(pad + z, &fcs, 4), z += 4;
    }
    int left = hn + n + z, count = (left + size - 1) / size;
    if (available(r) < (u32)count) {
        NS(NS_RXMISS_NODESC);
        goto miss;
    }
    u64 addr[8], desc[8];
    if (count > 8)
        goto miss;
    for (int i = 0; i < count; i++) {
        desc[i] = base(r) + (R(r + HEAD) + i) % (R(r + LEN) / 16) * 16;
        if (!valid(desc[i], 16))
            goto miss;
        addr[i] = le64(cpu->ram + desc[i]);
        if (!valid(addr[i], min(size, left - i * size)))
            goto miss;
    }
    count_frame(h, total, 0);
    int status = 3;
    u16 etype = get16(h + 12);
    if (etype == 0x800) {
        if (R(RXCSUM) & 0x100)
            status |= 0x40;
        if ((R(RXCSUM) & 0x200) && !(get16(h + 20) & 0x3fff))
            status |= h[23] == 6 ? 32 : h[23] == 17 ? (e1000() ? 32 : 48) : 0;
    } else if (etype == 0x86dd && hn >= 54 && ip6_on()) {
        if (R(RXCSUM) & 0x200)
            status |= h[20] == 6 ? 32 : h[20] == 17 ? (e1000() ? 32 : 48) : 0;
    }
    const u8 *part[] = {h, p, pad};
    int lens[] = {hn, n, z}, j = 0;
    for (int i = 0; i < count; i++) {
        int len = min(left, size);
        for (int off = 0; off < len;) {
            if (!lens[j]) {
                j++;
                continue;
            }
            int k = min(lens[j], len - off);
            write_ram(addr[i] + off, part[j], k);
            part[j] += k, lens[j] -= k, off += k;
        }
        left -= len;
        u64 st = left ? 1 : status;
        u64 result = ext ? st | (u64)len << 32 : len | st << 32;
        if (ext)
            ram_write(cpu, desc[i], &info, 8);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        ram_write(cpu, desc[i] + 8, &result, 8);
        advance(r);
    }
    int low = available(r) <= R(r + LEN) >> (5 + (R(RCTL) >> 8 & 3));
    cause((1 << (20 + q)) | 128 | (low ? 16 : 0));
    return 1;
miss:
    NS(NS_RXMISS);
    R(0x4010)++, R(0x40a0)++;
    cause(64);
    return 0;
}

typedef struct {
    u8 ctx[16], frame[65536 + 256];
    int n, bad, opts, tso;
} Tx;
static Tx tx[2];
static void output(u8 *p, int n) {
    if (!link_up || n < 14)
        return;
#ifdef NET_TEST
    net_test_output(p, n);
#endif
    count_frame(p, n < 60 ? 64 : n + 4, 1);
    route(p, n);
}
static u32 pseudo6(const u8 src[16], const u8 dst[16], int proto, u32 len) {
    u32 s = sum(0, src, 16);
    s = sum(s, dst, 16);
    return s + (len >> 16) + (len & 65535) + (u32)proto;
}
static void insert(u8 *p, int n, int start, int at, int end, int udp_zero) {
    if (!end)
        end = n - 1;
    if (start <= at && at + 1 <= end && end < n) {
        u16 cs = check(sum(0, p + start, end + 1 - start));
        put16(p + at, udp_zero && !cs ? 65535 : cs);
    }
}
static int ip6_next_proto(const u8 *p, int ip, int tcp) {
    int proto = p[ip + 6], off = ip + 40;
    for (int hops = 0; off < tcp && hops < 8; hops++) {
        if ((proto != 0 && proto != 43 && proto != 60) || off + 2 > tcp)
            return -1;
        int hlen = (p[off + 1] + 1) * 8;
        if (off + hlen > tcp)
            return -1;
        proto = p[off], off += hlen;
    }
    return off == tcp ? proto : -1;
}
static void segment(Tx *t) {
    u8 *p = t->frame, *c = t->ctx, header[256];
    int ip = c[0], tcp = c[4], h = c[13], mss = le16(c + 14), n = t->n - h;
    if (ip < 14 || h > t->n || n <= 0 || !mss)
        return;
    if (ip6_on() && !(c[11] & 2) && ip + 40 <= tcp && tcp + 20 <= h &&
        p[ip] >> 4 == 6 && ip6_next_proto(p, ip, tcp) == 6 && mss + h - (ip + 40) <= 65535) {
        memcpy(header, p, h);
        u32 seq = get32(p + tcp + 4);
        for (int off = 0; off < n;) {
            int k = min(mss, n - off), len = h + k - tcp;
            u8 *b = p + off;
            memcpy(b, header, h); // reuse space already sent
            put16(b + ip + 4, h + k - (ip + 40));
            put32(b + tcp + 4, seq + off);
            if (off + k != n)
                b[tcp + 13] &= ~9;
            put16(b + tcp + 16, 0);
            put16(b + tcp + 16, check(sum(pseudo6(b + ip + 8, b + ip + 24, 6, len), b + tcp, len)));
            output(b, h + k);
            off += k;
        }
        R(0x40f8)++;
        return;
    }
    if (tcp < ip + 20 || h < tcp + 20 || p[ip] >> 4 != 4 || p[ip + 9] != 6 || mss + h - ip > 65535)
        return;
    memcpy(header, p, h);
    u32 seq = get32(p + tcp + 4);
    u16 id = get16(p + ip + 4);
    for (int off = 0; off < n;) {
        int k = min(mss, n - off), len = h + k - tcp;
        u8 *b = p + off;
        memcpy(b, header, h); // reuse space already sent
        put16(b + ip + 2, h + k - ip), put16(b + ip + 4, id++);
        put32(b + tcp + 4, seq + off);
        if (off + k != n)
            b[tcp + 13] &= ~9;
        put16(b + ip + 10, 0), put16(b + tcp + 16, 0);
        put16(b + ip + 10, check(sum(0, b + ip, tcp - ip)));
        put16(b + tcp + 16, check(sum(sum(len + 6, b + ip + 12, 8), b + tcp, len)));
        output(b, h + k);
        off += k;
    }
    R(0x40f8)++;
}
static void transmit(int q) {
    int r = TX + q * 256, cnt = available(r);
    if (!master() || !(R(TCTL) & 2) || !cnt)
        return;
    Tx *t = tx + q;
    u32 irq = 2;
    while (cnt--) {
        u64 a = base(r) + R(r + HEAD) * 16;
        if (!valid(a, 16))
            break;
        u8 d[16];
        memcpy(d, cpu->ram + a, 16);
        int cmd = d[11], ext = cmd & 32;
        if (ext && !(d[10] & 16))
            memcpy(t->ctx, d, 16);
        else {
            int len = le32(d + 8) & (ext ? 0xfffff : 65535);
            u64 b = le64(d);
            if (!t->n)
                t->opts = ext ? d[13] : 0, t->tso = ext && (cmd & 4);
            if (len && ((u32)len > sizeof t->frame - t->n || !valid(b, len)))
                t->bad = 1;
            if (!t->bad && len)
                memcpy(t->frame + t->n, cpu->ram + b, len), t->n += len;
            if (cmd & 1) {
                if (!t->bad && t->tso)
                    segment(t);
                else if (!t->bad) {
                    for (int i = 0; i < 2; i++)
                        if (t->opts & (1 << i)) {
                            u8 *c = t->ctx + 4 * i;
                            insert(t->frame, t->n, c[0], c[1], le16(c + 2), ip6_on() && i == 1 && !(t->ctx[11] & 3));
                        }
                    if (!ext && (cmd & 4)) { // IP checksum: over the IP header (IHL), not the whole frame
                        int s = d[13], e = 0;
                        if (s < t->n && t->frame[s] >> 4 == 4 && (t->frame[s] & 15) >= 5)
                            e = s + (t->frame[s] & 15) * 4 - 1;
                        insert(t->frame, t->n, s, d[10], e, 0);
                    }
                    output(t->frame, t->n);
                }
                t->n = t->bad = 0;
            }
        }
        advance(r);
        if (cmd & 8) {
            d[12] |= 1;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            ram_write(cpu, a + 12, d + 12, 1);
            irq |= 1 | (1 << (22 + q));
        }
    }
    cause(irq);
}
int net_link(int up) {
    if (up >= 0 && !!up != link_up) {
        link_up = !!up;
        R(NIC_STATUS) = link_up ? R(NIC_STATUS) | 2 : R(NIC_STATUS) & ~2u;
        phy[1] = link_up ? phy[1] | 4 : phy[1] & ~4u;
        cause(4);
        if (link_up) {
            resume_rx();
            ip6_link_up();
        }
    }
    return link_up;
}
static void nvm_fill(void) {
    memset(nvm, 0, sizeof nvm);
    memcpy(nvm, mac, 6);
    nvm[5] = 0x1083, nvm[10] = 0x4000, nvm[12] = 0x8086, nvm[13] = net_82573() ? 0x109a : 0x10d3;
    nvm[15] = 0x4d0, nvm[18] = 0x7e00;
    if (e1000())
        nvm[11] = 0x1e, nvm[13] = 0x100e, nvm[14] = 0x8086;
    nvm[63] = 0xbaba;
    for (int k = 0; k < 63; k++)
        nvm[63] -= nvm[k];
}
static void reset(void) {
    memset(reg, 0, sizeof reg), memset(tx, 0, sizeof tx);
    memset(phy, 0, sizeof phy), memset(pages, 0, sizeof pages);
    memset(next_irq, 0, sizeof next_irq);
    bits = spi = index_reg = signaled = irq_due = 0;
    R(CTRL) = 0x241, R(NIC_STATUS) = link_up ? 0x80083 : 0x80081, R(EECD) = 0x10310 | 4 << 11;
    R(EERD) = 2, R(0x38) = 0x8100, R(0x1000) = 0x140014, R(0x1008) = 40;
    R(0x1010) = 0x40000, R(0x5b50) = 1 << 9, R(RXCSUM) = 0x300;
    memcpy(client, mac, 6);
    R(RAL) = le32(mac), R(RAL + 4) = 0x80000000 | le16(mac + 4);
    phy[0] = 0x1140, phy[1] = link_up ? 0x796d : 0x7969, phy[2] = 0x141, phy[3] = net_82573() ? 0xcc0 : 0xcb1;
    phy[4] = 0xde1, phy[5] = 0xcde1, phy[6] = 1, phy[9] = 0x200, phy[10] = 0x3800;
    phy[15] = 0x3000, phy[16] = 0x68, phy[17] = 0xac00;
    if (e1000()) {
        R(NIC_STATUS) &= ~0x80000u, R(EECD) = 0x100, R(EERD) = 0x10, R(0x1000) = 0x100030, R(0x5b50) = 0;
        phy[3] = 0xc20;
    }
    interrupts();
}
void net_reset(void) {
    ip6_reset();
    nvm_fill();
    disconnect();
    memset(table, 0, sizeof table);
    for (int k = 0; k < 5; k++)
        table[k][3] = 1;
    pending = mode = 0;
    reset();
}
static u32 rd(u32 r) {
    if (r >= NET_REGS)
        return ~0u;
    u32 v = R(r);
    switch (r) {
    case NIC_STATUS: return master() ? v : v & ~(1 << 19);
    case ICR:
        if (v & R(IMS))
            v |= 1u << 31;
        // Read-to-clear once asserted. Linux sets CTRL_EXT bit 31 (PBA_CLR) and relies on it: its MSI-X "other"
        // handler re-raises the queue causes the read cleared, and a stuck LSC bit made the link flap (no DNS).
        if (e1000())
            v &= 0x1ffff;
        if (e1000() || !R(IMS) || (v >> 31))
            ack(~0u);
        return v;
    case ICS: return R(ICR);
    case IMC: return 0;
    case 0x4000 ... 0x41fc:
        if (r == 0x4088 || r == 0x4090 || r == 0x40c0 || r == 0x40c8)
            break;
        if (r == 0x408c || r == 0x4094 || r == 0x40c4 || r == 0x40cc)
            R(r - 4) = 0;
        R(r) = 0;
    }
    return v;
}
static void wr(u32 r, u32 v) {
    if (r >= NET_REGS)
        return;
    switch (r) {
    case CTRL: case 4:
        if (v & (1 << 26))
            reset();
        else {
            if (((R(CTRL) ^ v) & 64) && link_up)
                cause(4);
            R(CTRL) = v & 0x7fffffff;
        }
        return;
    case NIC_STATUS: case 0x4000 ... 0x41fc: return;
    case EXT: v &= ~((1 << 13) | (1 << 12)); break;
    case EECD: eecd(v); return;
    case EERD:
        if (v & 1) {
            int old = e1000();
            u32 i = old ? v >> 8 & 63 : v >> 2 & 0x3fff;
            v = (old ? i << 8 | 16 : i << 2 | 2) | (u32)(i < 1024 ? nvm[i] : 65535) << 16;
        }
        break;
    case MDIC: mdic(v); return;
    case ICR: ack(v); return;
    case ICS: cause(v); return;
    case IMS:
        if (mode == 2 && (R(EXT) >> 31))
            for (int i = 0; i < 5; i++)
                if (v & (1 << (20 + i)))
                    pending &= ~(1 << (R(IVAR) >> (4 * i) & 7));
        R(IMS) |= v & 0x1ffffff;
        interrupts();
        return;
    case IMC: R(IMS) &= ~v; interrupts(); return;
    case IVAR: R(r) = v; interrupts(); return;
    case ITR: case EITR ... EITR + 16: v &= 65535; break;
    case RX: case RX + 256: case TX: case TX + 256: v &= ~15u; break;
    case RX + LEN: case RX + 256 + LEN: case TX + LEN: case TX + 256 + LEN: v &= 0xfff80; break;
    case RX + TAIL: case RX + 256 + TAIL:
        R(r) = v & 65535;
        if (stalled)
            resume_rx();
        return;
    case RX + HEAD: case RX + 256 + HEAD:
    case TX + HEAD: case TX + 256 + HEAD: v &= 65535; break;
    case TX + TAIL: case TX + 256 + TAIL:
        R(r) = v & 65535;
        transmit((r - TX) >> 8);
        return;
    case TCTL: R(r) = v; transmit(0), transmit(1); return;
    }
    R(r) = v;
}
int net_mmio(int bar, u32 r, void *b, int n, int write) {
    while (n > 0) {
        int off = r & 3, k = min(n, 4 - off);
        u32 a = r - off, v = 0;
        if (bar == 3) {
            if (a < sizeof table) {
                u32 *t = &table[a / 16][a >> 2 & 3];
                if (write) {
                    memcpy((u8 *)t + off, b, k);
                    interrupts();
                } else
                    v = *t;
            } else if (a == 0x2000)
                v = pending;
        } else if (write) {
            if (k < 4 && a < NET_REGS && a != ICR && a != ICS && a != IMC)
                v = R(a);
            memcpy((u8 *)&v + off, b, k);
            wr(a, v);
        } else
            v = rd(a);
        if (!write)
            memcpy(b, (u8 *)&v + off, k);
        b = (u8 *)b + k, r += k, n -= k;
    }
    return 1;
}
#ifdef NET_TEST
void net_test_set_stalled(int s) { stalled = s; }
#endif
static int net_reg_fast_ok(u32 a, int write) {
    if (!write)
        return a != ICR; // ICR read calls ack(~0u) -> interrupts()
    switch (a) {
    case CTRL: case 4: case MDIC:
    case ICR: case ICS: case IMS: case IMC: case IVAR:
    case TCTL: case TX + TAIL: case TX + 256 + TAIL:
        return 0;
    case RX + TAIL: case RX + 256 + TAIL:
        return !stalled;
    }
    return 1;
}
int net_mmio_fast(int bar, u32 r, u64 *v, int n, int write) {
    if (n <= 0 || n > 8)
        return 0;
    if ((r & 3) && (r & 3) + (u32)n > 4)
        return 0; // fall back on unaligned accesses spanning two registers
    if (bar == 3) {
        if (write || r > NET_MSIX - (u32)n)
            return 0; // BAR3 writes call interrupts()
    } else if (bar == 0) {
        if (r > NET_REGS - (u32)n)
            return 0;
        u32 off0 = r, rem = (u32)n;
        while (rem > 0) {
            u32 off = off0 & 3, k = rem < 4 - off ? rem : 4 - off;
            if (!net_reg_fast_ok(off0 - off, write))
                return 0;
            off0 += k, rem -= k;
        }
    } else
        return 0;
    u64 x = write ? *v : 0;
    net_mmio(bar, r, &x, n, write);
    if (!write)
        *v = x;
    return 1;
}
u32 net_io(u32 off, int write, u32 v) {
    if (!off)
        return write ? (index_reg = v & ~3u) : index_reg;
    if (off == 4) {
        if (!write)
            return rd(index_reg);
        wr(index_reg, v);
    }
    return 0;
}

/* ---- the private link ---- */
enum { GUEST = 0x0a00020f, GATE = 0x0a000202, DNS = 0x0a000203, MTU = 1500, NGUEST6 = 8, NHOST6 = 64 };
static const u8 prefix6[8] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0}; // fd53:4600::/64
static const u8 router_ll6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const u8 router_ula6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const u8 dns6[16] = {0xfd, 0x53, 0x46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};
static const u8 all_nodes6[16] = {0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
static u8 guest6[NGUEST6][16];
static int guest6_n;
static u8 host6[NHOST6][16];
static int host6_n;
static u32 fragid6;
static int ip6_up = -1, ip6_ever_up, ip6_ra_pending, ip6_down_ras;
static int ip6_rs_pending, ip6_rs_has_mac;
static u8 ip6_rs_dst[16], ip6_rs_mac[6];
static u64 ip6_probe_due, ip6_ra_due;
static u16 ipid;
static int is_zero(const u8 *p, int n) {
    for (int i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}
static int is_ll6(const u8 ip[16]) { return ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80; }
static int is_ours6(const u8 ip[16]) {
    return !memcmp(ip, router_ll6, 16) || !memcmp(ip, router_ula6, 16) || !memcmp(ip, dns6, 16);
}
static void guest6_add(const u8 ip[16]) {
    if (is_zero(ip, 16) || ip[0] == 0xff || is_ours6(ip))
        return;
    for (int i = 0; i < guest6_n; i++)
        if (!memcmp(guest6[i], ip, 16))
            return;
    if (guest6_n < NGUEST6)
        memcpy(guest6[guest6_n++], ip, 16);
    else {
        memmove(guest6[0], guest6[1], (NGUEST6 - 1) * 16);
        memcpy(guest6[NGUEST6 - 1], ip, 16);
    }
}
static int guest6_known(const u8 ip[16]) {
    for (int i = 0; i < guest6_n; i++)
        if (!memcmp(guest6[i], ip, 16))
            return 1;
    return 0;
}
static void ether(u8 *b, const u8 *to, u16 type) {
    memcpy(b, to, 6), memcpy(b + 6, router, 6), put16(b + 12, type);
}
static void ether6(u8 *b, const u8 dst[16]) {
    u8 to[6];
    if (dst[0] == 0xff)
        to[0] = 0x33, to[1] = 0x33, memcpy(to + 2, dst + 12, 4);
    else
        memcpy(to, client, 6);
    ether(b, to, 0x86dd);
}
static void ipv6(u8 *b, const u8 src[16], const u8 dst[16], int next, int n, int hop) {
    ether6(b, dst);
    b += 14;
    put32(b, 0x60000000u), put16(b + 4, n), b[6] = next, b[7] = hop;
    memcpy(b + 8, src, 16), memcpy(b + 24, dst, 16);
}
static void datagram6(const u8 src[16], const u8 dst[16], int proto, const u8 *p, int n, int hop) {
    if (n <= MTU - 40) {
        u8 h[54];
        ipv6(h, src, dst, proto, n, hop);
        receive(h, sizeof h, p, n);
        return;
    }
    u32 id = ++fragid6;
    for (int i = 0; i < n;) {
        int k = n - i > 1448 ? 1448 : n - i;
        u8 h[62];
        ipv6(h, src, dst, 44, k + 8, hop);
        h[54] = proto, h[55] = 0;
        put16(h + 56, (u16)(i | (i + k < n ? 1 : 0))), put32(h + 58, id);
        if (!receive(h, sizeof h, p + i, k))
            break;
        i += k;
    }
}
static void udp6(const u8 src[16], const u8 dst[16], int sport, int dport, u8 *b, int len) {
    int n = len + 8;
    put16(b, sport), put16(b + 2, dport), put16(b + 4, n), put16(b + 6, 0);
    u16 c = check(sum(pseudo6(src, dst, 17, n), b, n));
    put16(b + 6, c ? c : 65535);
    datagram6(src, dst, 17, b, n, 64);
}
static void send_ra(const u8 dst[16], const u8 *dst_mac) {
    int up = ip6_up > 0;
    u8 b[88] = {0};
    b[0] = 134, b[4] = 64; // RA, cur hop limit 64, M=0 O=0 (SLAAC only)
    put16(b + 6, up ? 1800 : 0);
    b[16] = 1, b[17] = 1, memcpy(b + 18, router, 6); // source link-layer address
    b[24] = 5, b[25] = 1, put32(b + 28, MTU);        // MTU 1500
    int len = 32;
    if (up || ip6_ever_up) { // never advertise prefix or RDNSS if the Mac has had no IPv6 route
        b[32] = 3, b[33] = 4, b[34] = 64, b[35] = 0xc0;  // prefix /64, L=1 A=1
        put32(b + 36, up ? 86400 : 7200), put32(b + 40, up ? 14400 : 0);
        memcpy(b + 48, prefix6, 8);
        b[64] = 25, b[65] = 3, put32(b + 68, up ? 1800 : 0); // RDNSS
        memcpy(b + 72, dns6, 16);
        len = 88;
    }
    put16(b + 2, check(sum(pseudo6(router_ll6, dst, 58, len), b, len)));
    u8 h[54];
    ipv6(h, router_ll6, dst, 58, len, 255);
    if (dst_mac)
        memcpy(h, dst_mac, 6);
    receive(h, sizeof h, b, len);
}
static void send_na(const u8 target[16], const u8 dst[16], const u8 *dst_mac, int solicited) {
    u8 b[32] = {0};
    b[0] = 136, b[4] = 0xa0 | (solicited ? 0x40 : 0); // R|O (+S when solicited)
    memcpy(b + 8, target, 16);
    b[24] = 2, b[25] = 1, memcpy(b + 26, router, 6); // target link-layer address
    put16(b + 2, check(sum(pseudo6(target, dst, 58, sizeof b), b, sizeof b)));
    u8 h[54];
    ipv6(h, target, dst, 58, sizeof b, 255);
    if (dst_mac)
        memcpy(h, dst_mac, 6);
    receive(h, sizeof h, b, sizeof b);
}
static void icmp6_unreach(const u8 *ip, int ip_len, int code) {
    const u8 *src = ip + 8, *dst = ip + 24;
    if (dst[0] == 0xff || is_zero(src, 16) || src[0] == 0xff)
        return; // RFC 4443: never answer multicast or unspecified with an error
    int copy = min(ip_len, 1280 - 40 - 8);
    u8 b[1280 - 40];
    b[0] = 1, b[1] = code, put16(b + 2, 0), put32(b + 4, 0);
    memcpy(b + 8, ip, copy);
    const u8 *rsrc = is_ll6(src) ? router_ll6 : router_ula6;
    put16(b + 2, check(sum(pseudo6(rsrc, src, 58, 8 + copy), b, 8 + copy)));
    datagram6(rsrc, src, 58, b, 8 + copy, 64);
}
static void arp(const u8 *p, int n) {
    if (n < 42 || get32(p + 14) != 0x10800 || get32(p + 18) != 0x6040001)
        return;
    u32 ip = get32(p + 38);
    if (ip != GATE && ip != DNS)
        return;
    u8 b[42];
    ether(b, p + 22, 0x806);
    memcpy(b + 14, p + 14, 8), b[21] = 2;
    memcpy(b + 22, router, 6), put32(b + 28, ip), memcpy(b + 32, p + 22, 10);
    receive(b, sizeof b, 0, 0);
}
static void ipv4(u8 *b, u32 src, u32 dst, int proto, int n, u16 id, u16 frag) {
    ether(b, dst == ~0u ? broadcast : client, 0x800);
    b += 14;
    put16(b, 0x4500), put16(b + 2, n + 20), put16(b + 4, id), put16(b + 6, frag);
    b[8] = 64, b[9] = proto, put16(b + 10, 0), put32(b + 12, src), put32(b + 16, dst);
    put16(b + 10, check(sum(0, b, 20)));
}
static void datagram(u32 src, u32 dst, int proto, const u8 *p, int n) {
    u16 id = ++ipid;
    for (int i = 0; i < n;) {
        u8 h[34];
        int k = min(n - i, MTU - 20);
        ipv4(h, src, dst, proto, k, id, (i / 8) | (i + k < n ? 0x2000 : 0));
        if (!receive(h, sizeof h, p + i, k))
            break;
        i += k;
    }
}
static void udp(u32 src, u32 dst, int sport, int dport, u8 *b, int len) {
    int n = len + 8;
    put16(b, sport), put16(b + 2, dport), put16(b + 4, n), put16(b + 6, 0);
    u32 pseudo = (src >> 16) + (src & 65535) + (dst >> 16) + (dst & 65535) + 17 + n;
    u16 c = check(sum(pseudo, b, n));
    put16(b + 6, c ? c : 65535);
    datagram(src, dst, 17, b, n);
}
static void dhcp(const u8 *p, int n) {
    if (n < 240 || p[0] != 1 || p[1] != 1 || p[2] != 6 || get32(p + 236) != 0x63825363)
        return;
    int type = 0;
    u32 requested = get32(p + 12);
    for (int i = 240; i < n;) {
        int tag = p[i++];
        if (!tag)
            continue;
        if (tag == 255 || i == n)
            break;
        int len = p[i++];
        if (i + len > n)
            return;
        if (tag == 53 && len == 1)
            type = p[i];
        if (tag == 54 && len == 4 && get32(p + i) != GATE)
            return;
        if (tag == 50 && len == 4)
            requested = get32(p + i);
        i += len;
    }
    if (type != 1 && type != 3 && type != 8)
        return;
    int reply = type == 1 ? 2 : type == 3 && requested && requested != GUEST ? 6 : 5;
    u8 b[308] = {0}, *d = b + 8;
    d[0] = 2, d[1] = 1, d[2] = 6;
    memcpy(d + 4, p + 4, 8), memcpy(d + 28, p + 28, 16);
    if (reply != 6 && type != 8)
        put32(d + 16, GUEST);
    put32(d + 20, GATE), put32(d + 236, 0x63825363);
    // 252 is where a proxy's settings are: none (an empty line). Windows 7 otherwise looks for them for 5 s at each request
    // to a shared folder.
    u8 opts[] = {53, 1, reply, 54, 4, 10, 0, 2, 2, 1, 4, 255, 255, 255, 0, 3, 4, 10, 0, 2, 2,
                 6, 4, 10, 0, 2, 3, 252, 1, '\n', 51, 4, 0, 1, 81, 128, 255};
    if (reply == 6)
        opts[9] = 255;
    if (type == 8)
        opts[30] = 255;
    memcpy(d + 240, opts, sizeof opts);
    udp(GATE, ~0u, 67, 68, b, 300);
}

/* ---- sockets ---- */
enum { NFLOW = 256, NFWD = 16, CAP = 1 << 20, WSHIFT = 4, SYN = 2, FIN = 1, RST = 4, ACK = 16, PSH = 8 };
#define SEC 1000000000ull
enum { IP6_PROBE_S = 5, IP6_RA_S = 300, IP6_DOWN_RAS = 3, IP6_DOWN_RA_S = 10 };
typedef struct {
    int v6;
    u32 ip, serial;
    u8 ip6[16], src6[16];
    u16 port, local;
    int fd, proto, events;
    u64 idle, retry;
    int connecting, incoming, established, attempts, dup, mss, scale, shift, ws;
    u32 rcv, una, wl1, wl2;
    int window, stalled;
    int start, used, sent, out, queued;
    int eof, fin, finack, shut, closed;
    int uplink;
    int dns_srv, dns_ok; // DNS flows: which of the Mac's servers (index + 1) and whether it answered
    u64 dns_t;           // when the query went out
    struct sockaddr_in peer;
    u8 *data, *buf;
} Flow;
typedef struct {
    int fd, proto, events;
    u16 guest;
} Fwd;
static Flow flows[NFLOW];
static Fwd fwd[NFWD];
static int nfwd;
static u32 serial;
static struct sockaddr_storage resolver;
// The Mac's DNS servers, read again every 5 s while guests make DNS flows, so switching networks takes effect in a
// running machine; when the one in use leaves a query unanswered for 2 s, the next takes over.
enum { NDNS = 4 };
static struct sockaddr_storage dns_servers[NDNS];
static int dns_n, dns_cur;
static u64 dns_lost; // when an unanswered query went out whose flow had to make room for another
#ifndef NET_TEST
static u64 dns_read_at;
static int dns_want; // the worker reads the Mac's list again outside the lock
static int read_servers(struct sockaddr_storage *list);
static void apply_servers(const struct sockaddr_storage *list, int n);
#endif
static void dns_pick(void) {
    if (dns_n)
        memcpy(&resolver, &dns_servers[dns_cur % dns_n], sizeof resolver);
}
static void dns_forget(void); // open flows no longer count for or against the server in use
#ifdef NET_TEST
void net_test_dns_list(int n) { // n fake servers (the flows still use net_test_dns), the first in use
    n = n < 0 ? 0 : n > NDNS ? NDNS : n;
    memset(dns_servers, 0, sizeof dns_servers);
    for (int k = 0; k < n; k++)
        dns_servers[k].ss_family = AF_INET, dns_servers[k].ss_len = sizeof(struct sockaddr_in);
    dns_n = n, dns_cur = 0;
    dns_pick(), dns_forget();
}
int net_test_dns_cur(void) { return dns_cur; }
int net_test_count(int proto) {
    int n = 0;
    for (Flow *a = flows; a < flows + NFLOW; a++)
        n += a->proto == proto;
    return n;
}
void net_test_dns_age(u64 ns) { // make every DNS flow's query older
    for (Flow *a = flows; a < flows + NFLOW; a++)
        if (a->proto && a->dns_srv)
            a->dns_t = a->dns_t > ns ? a->dns_t - ns : 0;
    if (dns_lost)
        dns_lost = dns_lost > ns ? dns_lost - ns : 1;
}
#endif
static int pipes[2] = {-1, -1}, waiting, stopping, ready;
static pthread_t thread;
#ifdef NET_TEST
u32 net_test_addr;
u8 net_test_addr6[16];
int net_test_listener = -1, net_test_datagram = -1;
int net_test_tcp = -1, net_test_udp = -1, net_test_dns = -1;
int net_test_tcp6 = -1, net_test_udp6 = -1;
int (*net_test_ip6_route)(void);
void net_test_ip6_recheck(void) {
    ip6_probe_due = 0;
    wake();
}
void net_test_ip6_age_ra(u64 ns) {
    if (ip6_ra_due)
        ip6_ra_due = ip6_ra_due > ns ? ip6_ra_due - ns : 1;
    wake();
}
void net_test_ip6_add_host(const u8 ip[16]) {
    if (host6_n < NHOST6)
        memcpy(host6[host6_n++], ip, 16);
    else
        memcpy(host6[NHOST6 - 1], ip, 16);
}
#endif
static void ip6_reset(void) {
    const char *e = getenv("SF_IPV6");
    ip6_disabled = e && !strcmp(e, "0");
    guest6_n = 0, host6_n = 0, fragid6 = 0;
    ip6_up = -1, ip6_ever_up = 0, ip6_ra_pending = 0, ip6_down_ras = 0;
    ip6_rs_pending = 0, ip6_rs_has_mac = 0;
    ip6_probe_due = 0, ip6_ra_due = 0;
}
static void ip6_link_up(void) {
    if (ip6_on() && (ip6_up > 0 || ip6_down_ras > 0))
        ip6_ra_pending = 1, ready = 1, pc_kick();
}
static void wake(void) {
    if (waiting) {
        waiting = 0;
        while (write(pipes[1], "w", 1) < 0 && errno == EINTR)
            ;
    }
}
static void drop(Flow *f) {
    if (f->proto) {
        if (f->fd >= 0)
            close(f->fd);
        free(f->data), free(f->buf);
        memset(f, 0, sizeof *f);
        wake();
    }
}
static void dns_forget(void) {
    dns_lost = 0;
    for (Flow *a = flows; a < flows + NFLOW; a++)
        a->dns_srv = 0;
}
static struct Fragment {
    u64 until;
    u32 dst;
    u16 id, proto;
    int end, have;
    u8 map[8192], data[65536];
} fragments[8];

static void disconnect(void) {
    ready = stalled = 0;
    wake();
    memset(fragments, 0, sizeof fragments);
    for (int k = 0; k < NFLOW; k++)
        drop(flows + k);
}
static int blocked(u32 ip) {
    return ip >> 24 == 127 || !(ip >> 24) || ip >= 0xe0000000 || (ip >> 8) == (GATE >> 8);
}
static int read_host6(u8 list[NHOST6][16]) { // Mac's own IPv6 interface addresses; called outside pc_lock
    struct ifaddrs *ifas = 0;
    if (getifaddrs(&ifas) < 0)
        return -1;
    int n = 0;
    for (struct ifaddrs *ifa = ifas; ifa && n < NHOST6; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6)
            continue;
        const u8 *a = ((const struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr.s6_addr;
        if (is_zero(a, 12) || is_ll6(a) || a[0] == 0xff)
            continue;
        int dup = 0;
        for (int i = 0; i < n; i++)
            if (!memcmp(list[i], a, 16)) {
                dup = 1;
                break;
            }
        if (!dup)
            memcpy(list[n++], a, 16);
    }
    freeifaddrs(ifas);
    return n;
}
static int blocked6(const u8 ip[16]) {
    if (is_zero(ip, 12)) // ::/96 (includes :: and ::1 loopback)
        return 1;
    if (is_zero(ip, 10) && ip[10] == 0xff && ip[11] == 0xff) // ::ffff:0:0/96 (IPv4-mapped)
        return 1;
    if (is_zero(ip, 8) && ip[8] == 0xff && ip[9] == 0xff && !ip[10] && !ip[11]) // ::ffff:0:0:0/96 (IPv4-translated)
        return 1;
    static const u8 nat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!memcmp(ip, nat64, 12) && blocked(get32(ip + 12))) // 64:ff9b::/96 embedding a blocked IPv4 address
        return 1;
    if (is_ll6(ip)) // fe80::/10 (link-local)
        return 1;
    if (ip[0] == 0xfe && (ip[1] & 0xc0) == 0xc0) // fec0::/10 (site-local)
        return 1;
    if (ip[0] == 0xff) // ff00::/8 (multicast)
        return 1;
    if (!memcmp(ip, prefix6, 8)) // fd53:4600::/64 (our own prefix)
        return 1;
    for (int i = 0; i < host6_n; i++)
        if (!memcmp(ip, host6[i], 16))
            return 1;
    return 0;
}
static int probe_ip6_route(
#ifdef NET_TEST
    int (*fn)(void)
#else
    void
#endif
) {
#ifdef NET_TEST
    return fn ? !!fn() : 0;
#else
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in6 a = {.sin6_len = sizeof a, .sin6_family = AF_INET6, .sin6_port = htons(53)};
    static const u8 probe_dst[16] = {0x20, 0x01, 0x48, 0x60, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88};
    memcpy(&a.sin6_addr, probe_dst, 16);
    int ok = connect(fd, (void *)&a, sizeof a) == 0;
    close(fd);
    return ok;
#endif
}
static int again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static int nonblock(int fd) { return fcntl(fd, F_SETFL, O_NONBLOCK); }
static int over(const Flow *f) { return f->proto == 6 && f->closed && f->finack; } // both sides have sent and got everything
/* UDP and ICMP have no end to see, so their flows wait out a timeout. When the table is full, a finished TCP connection makes
 * room, else the flow that has been quiet longest (the guest asks again if it still cared); an open TCP connection never does. */
static Flow *evict(int file) { // file: it must free one
    Flow *f = 0;
    for (Flow *a = flows; a < flows + NFLOW; a++)
        if (a->proto && (a->proto != 6 || over(a)) && (!file || a->fd >= 0) &&
            (!f || over(a) > over(f) || (over(a) == over(f) && a->idle < f->idle)))
            f = a;
    if (f && f->dns_srv && !f->dns_ok && !dns_lost)
        dns_lost = f->dns_t;
    if (f)
        drop(f), NS(NS_EVICT);
    return f;
}
static int is_dns_flow(const Flow *f) {
    return f->port == 53 && (f->v6 ? !memcmp(f->ip6, dns6, 16) : f->ip == DNS);
}
static u64 quiet(const Flow *f) { // how long to keep a flow after a reply: a lookup's port is done once it is answered
    return (f->proto == 17 && is_dns_flow(f) && f->dns_ok ? 10 : 60) * SEC;
}
static Flow *lookup(int v6, int proto, u32 ip, const u8 *ip6, const u8 *src6, u16 port, u16 local, int create) {
    Flow *f = 0;
    for (Flow *a = flows; a < flows + NFLOW; a++) {
        if (!a->proto) {
            if (!f)
                f = a;
        } else if (a->proto == proto && a->v6 == v6 && a->port == port && a->local == local &&
                   (v6 ? !memcmp(a->ip6, ip6, 16) && !memcmp(a->src6, src6, 16) : a->ip == ip))
            return a;
    }
    if (!create)
        return 0;
    struct sockaddr_in addr = {.sin_len = sizeof addr, .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(ip)};
    struct sockaddr_in6 addr6 = {.sin6_len = sizeof addr6, .sin6_family = AF_INET6, .sin6_port = htons(port)};
    if (v6)
        memcpy(&addr6.sin6_addr, ip6, 16);
    struct sockaddr *sa = v6 ? (void *)&addr6 : (void *)&addr;
    int fd = -1, davfd = -1;
    int dns_flow = v6 ? (ip6_up > 0 && !memcmp(ip6, dns6, 16) && port == 53 && proto != 1 && proto != 58)
                      : (ip == DNS && port == 53 && proto != 1);
    int is_blocked = v6 ? (blocked6(ip6) || ip6_up <= 0) : blocked(ip);
    if (dns_flow) {
        u64 now = host_ns();
#ifndef NET_TEST
        if (now - dns_read_at > 5 * SEC)
            dns_read_at = now, dns_want = 1, wake();
#endif
        if (dns_lost && now - dns_lost > 60 * SEC)
            dns_lost = 0;
        if (dns_n > 1 && dns_lost && now - dns_lost > 2 * SEC)
            dns_cur = (dns_cur + 1) % dns_n, dns_pick(), dns_forget();
        for (Flow *a = flows; a < flows + NFLOW && dns_n > 1; a++) // the server in use left a query unanswered
            if (a->proto && a->dns_srv && !a->dns_ok && now - a->dns_t > 2 * SEC) {
                dns_cur = (dns_cur + 1) % dns_n, dns_pick(), dns_forget();
                break;
            }
    }
    if (!f && ((dns_flow && resolver.ss_family) || (!v6 && proto == 6 && ip == GATE && port == 80) || !is_blocked))
        f = evict(0);
    if (!f)
        return 0;
    if (dns_flow && resolver.ss_family)
        sa = (void *)&resolver;
    else if (!v6 && proto == 6 && ip == GATE && port == 80) {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
            return 0;
        fcntl(pair[0], F_SETFD, FD_CLOEXEC), fcntl(pair[1], F_SETFD, FD_CLOEXEC);
        fd = pair[0], davfd = pair[1];
    } else if (is_blocked)
        return 0;
#ifdef NET_TEST
    int testfd = -1;
    if (sa == (void *)&resolver)
        testfd = net_test_dns;
    else if (!v6 && net_test_addr && ip == net_test_addr) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        testfd = proto == 6 ? net_test_tcp : net_test_udp;
    } else if (v6 && !is_zero(net_test_addr6, 16) && !memcmp(ip6, net_test_addr6, 16)) {
        addr6.sin6_addr = in6addr_loopback;
        testfd = proto == 6 ? net_test_tcp6 : proto == 17 ? net_test_udp6 : -1;
    }
    if (testfd >= 0) { // each flow owns a dup: drop() closes its fd, not the shared one
        if ((fd = dup(testfd)) < 0)
            return davfd >= 0 ? close(davfd) : 0, (Flow *)0;
    }
#endif
    int connected = fd >= 0;
    int sproto = proto == 58 ? IPPROTO_ICMPV6 : proto;
    if (!connected)
        fd = socket(sa->sa_family, proto == 6 ? SOCK_STREAM : SOCK_DGRAM, sproto);
    if (fd < 0 && errno == EMFILE && evict(1)) // out of files before the table was full
        fd = socket(sa->sa_family, proto == 6 ? SOCK_STREAM : SOCK_DGRAM, sproto);
    if (fd < 0)
        return davfd >= 0 ? close(davfd) : 0, (Flow *)0;
    int one = 1;
    if (nonblock(fd) || setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one))
        return close(fd), davfd >= 0 ? close(davfd) : 0, (Flow *)0;
    if (!connected && sa->sa_family == AF_INET6)
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
    if (proto == 6 && !connected)
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    int res = connected ? 0 : connect(fd, sa, sa->sa_len);
    if (res && (proto != 6 || errno != EINPROGRESS))
        return close(fd), davfd >= 0 ? close(davfd) : 0, (Flow *)0;
    *f = (Flow){.v6 = v6, .ip = ip, .port = port, .local = local, .proto = proto, .fd = fd, .serial = ++serial,
                .idle = host_ns() + 60 * SEC, .connecting = proto == 6, .mss = v6 ? 1440 : 1460};
    if (v6)
        memcpy(f->ip6, ip6, 16), memcpy(f->src6, src6, 16);
    if (sa == (void *)&resolver && proto == 17) // UDP lookups; TCP ones are rare and long-lived
        f->dns_srv = 1, f->dns_t = host_ns();
    if (davfd >= 0)
        dav_start(davfd, NULL);
    wake();
    return f;
}
static void packets(Flow *f) {
    u8 b[65536 + 8];
    for (int k = 0; k < 32; k++) {
        int n = recv(f->fd, b + 8, 65536, 0);
        if (n < 0) {
            if (!again())
                drop(f);
            return;
        }
        if (n > (f->v6 ? 65487 : 65507))
            continue;
        f->dns_ok = 1;
        if (f->dns_srv)
            dns_lost = 0;
        if (f->proto == 17) {
            if (f->v6)
                udp6(f->ip6, f->src6, f->port, f->local, b, n);
            else
                udp(f->ip, GUEST, f->port, f->local, b, n);
        } else if (f->proto == 58) {
            u8 *p = b + 8;
            if (n >= 8 && p[0] == 129 && p[1] == 0) {
                put16(p + 4, f->local), put16(p + 2, 0);
                put16(p + 2, check(sum(pseudo6(f->ip6, f->src6, 58, n), p, n)));
                datagram6(f->ip6, f->src6, 58, p, n, 64);
            }
        } else {
            u8 *p = b + 8;
            if (n >= 20 && *p >> 4 == 4) {
                int h = (p[0] & 15) * 4;
                if (h < 20 || h > n || get32(p + 12) != f->ip)
                    continue;
                p += h, n -= h;
            }
            if (n >= 8 && !get16(p)) {
                put16(p + 4, f->local), put16(p + 2, 0), put16(p + 2, check(sum(0, p, n)));
                datagram(f->ip, GUEST, 1, p, n);
            }
        }
        f->idle = host_ns() + quiet(f);
    }
}

/* ---- TCP. rcv is the next guest byte. data holds [una,una+used), including
 * sent bytes until acknowledged. buf is only needed when host send stalls. */
static int space(Flow *f) { return min(CAP - f->queued, 65535 << f->shift); }
static u32 snd(Flow *f) { return f->una + f->sent + (f->fin && !f->finack); }
static int emit(Flow *f, u32 seq, int flags, const u8 *p, int n) {
    u8 b[82] = {0};
    int off = f->v6 ? 54 : 34, h = 20;
    u8 *t = b + off;
    if (flags & SYN) {
        put32(t + 20, f->v6 ? 0x020405a0 : 0x020405b4), h += 4;
        if (f->ws)
            put32(t + 24, 0x01030300 | f->shift), h += 4;
    }
    if (f->v6)
        ipv6(b, f->ip6, f->src6, 6, h + n, 64);
    else
        ipv4(b, f->ip, GUEST, 6, h + n, ++ipid, 0x4000);
    put16(t, f->port), put16(t + 2, f->local), put32(t + 4, seq);
    if (flags & ACK)
        put32(t + 8, f->rcv);
    t[12] = h << 2, t[13] = flags;
    put16(t + 14, flags & SYN ? 65535 : space(f) >> f->shift);
    u32 ps = f->v6 ? pseudo6(f->ip6, f->src6, 6, h + n) : sum(6 + h + n, b + 26, 8);
    u32 s = sum(ps, t, h);
    put16(t + 16, check(sum(s, p, n)));
    return receive(b, off + h, p, n);
}
static void abort_flow(Flow *f) {
    emit(f, snd(f), RST | ACK, 0, 0);
    drop(f);
}
static void timer(Flow *f) {
    if (!f->retry) {
        NS(NS_TIMER_ARM);
        f->retry = host_ns() + (200000000ull << min(f->attempts, 5));
        wake();
    }
}
static void synack(Flow *f) {
    emit(f, f->una, f->incoming ? SYN : SYN | ACK, 0, 0);
    timer(f);
}
static void pump(Flow *f) {
    if (f->finack || !f->established)
        return;
    f->stalled = 0;
    int limit = min(f->used, f->window), rxblocked = 0;
    while (f->sent < limit) {
        int i = (f->start + f->sent) % CAP;
        int n = min(limit - f->sent, f->mss);
        u8 wrap[1460], *p = f->data + i;
        if (i + n > CAP) {
            int k = CAP - i;
            memcpy(wrap, f->data + i, (size_t)k);
            memcpy(wrap + k, f->data, (size_t)(n - k));
            p = wrap;
        }
        if (!emit(f, snd(f), ACK | (f->sent + n == f->used ? PSH : 0), p, n)) {
            NS(NS_PUMP_RXBLOCK);
            rxblocked = 1;
            break;
        }
        f->sent += n;
    }
    int send_fin = f->eof && !f->fin && f->sent == f->used && f->sent < f->window;
    if (send_fin)
        f->fin = emit(f, snd(f), FIN | ACK, 0, 0);
    if (!rxblocked && f->sent == limit && f->sent < f->used)
        NS(NS_PUMP_WINBLOCK);
    if (f->sent < limit || (send_fin && !f->fin))
        stalled = f->stalled = 1;
    if (f->used || f->eof)
        timer(f);
}
static void resume_rx(void) {
    stalled = 0;
    for (Flow *f = flows; f < flows + NFLOW; f++)
        if (f->stalled)
            pump(f);
}
static void retry(Flow *f) {
    NS(NS_RETRY_FIRE);
    f->retry = f->dup = 0;
    if (f->window && ++f->attempts > 10) {
        abort_flow(f);
        return;
    }
    if (!f->established) {
        NS(NS_RETRY_SYNACK);
        synack(f);
    } else if (!f->window) {
        NS(NS_RETRY_PERSIST);
        emit(f, f->una - 1, ACK, 0, 0); // persist probe
        timer(f);
    } else if (f->sent) {
        NS(NS_RETRY_RESEND);
        int n = min(min(f->mss, f->sent), f->window);
        u8 wrap[1460], *d = f->data + f->start;
        if (f->start + n > CAP) {
            int j = CAP - f->start;
            memcpy(wrap, d, (size_t)j), memcpy(wrap + j, f->data, (size_t)(n - j)), d = wrap;
        }
        emit(f, f->una, ACK, d, n);
        timer(f);
    } else if (f->fin) {
        NS(NS_RETRY_FIN);
        emit(f, f->una, FIN | ACK, 0, 0);
        timer(f);
    } else {
        NS(NS_RETRY_PUMP);
        pump(f);
    }
}
static void finish(Flow *f) {
    if (f->shut && !f->closed && !f->queued) {
        shutdown(f->fd, SHUT_WR);
        f->closed = 1;
    }
    if (over(f))
        f->idle = host_ns() + 30 * SEC, wake();
}
static void flush(Flow *f) {
    while (f->queued) {
        int n = send(f->fd, f->buf + f->out, min(f->queued, CAP - f->out), 0);
        if (n <= 0) {
            if (n < 0 && again()) {
                NS(NS_FLUSH_BLOCK);
                break;
            }
            abort_flow(f);
            return;
        }
        f->out = (f->out + n) % CAP, f->queued -= n;
    }
    finish(f);
    emit(f, snd(f), ACK, 0, 0);
}
static int forward(Flow *f, const u8 *p, int n) {
    int done = f->queued ? 0 : send(f->fd, p, n, 0);
    if (done < 0) {
        if (!again())
            return 0;
        done = 0;
    }
    if (done < n) {
        NS(NS_FWD_QUEUED);
        if (!f->buf && !(f->buf = malloc(CAP)))
            return 0;
        int i = (f->out + f->queued) % CAP, k = min(n - done, CAP - i);
        memcpy(f->buf + i, p + done, k), memcpy(f->buf, p + done + k, n - done - k);
        f->queued += n - done;
        wake();
    }
    f->rcv += n;
    return 1;
}
static void tcp_ready(Flow *f, int events) {
    NS(NS_TCPREADY);
    if (f->connecting) {
        int error = 0;
        socklen_t len = sizeof error;
        if (getsockopt(f->fd, SOL_SOCKET, SO_ERROR, &error, &len) || error)
            abort_flow(f);
        else
            f->connecting = 0, synack(f);
        return;
    }
    if (f->queued && events & (POLLOUT | POLLERR | POLLHUP))
        flush(f);
    if (!f->proto || f->eof || !(events & (POLLIN | POLLERR | POLLHUP)))
        return;
    if (!f->data && !(f->data = malloc(CAP))) {
        abort_flow(f);
        return;
    }
    int got = 0;
    while (f->used < CAP) {
        int i = (f->start + f->used) % CAP, room = CAP - f->used;
        int k = min(room, CAP - i);
        struct iovec vec[2] = {{f->data + i, (size_t)k}, {f->data, (size_t)(room - k)}};
        int n = readv(f->fd, vec, 1 + (room > k));
        if (n < 0) {
            if (again()) break;
            abort_flow(f);
            return;
        }
        if (!n) { f->eof = 1; break; }
        f->used += n, got += n;
    }
    if (f->used == CAP)
        NS(NS_CAPFULL);
    if (!got && !f->eof)
        return;
    if (got)
        f->idle = host_ns() + 7200 * SEC;
    pump(f);
}
static void options(Flow *f, const u8 *p, int h) {
    for (int i = 20; i < h;) {
        int tag = p[i++];
        if (!tag)
            return;
        if (tag == 1)
            continue;
        if (i == h || p[i] < 2 || i + p[i] - 1 > h)
            return;
        int len = p[i];
        if (tag == 2 && len == 4 && get16(p + i + 1) >= 64)
            f->mss = min(f->v6 ? 1440 : 1460, get16(p + i + 1));
        if (tag == 3 && len == 3)
            f->scale = min(14, p[i + 1]), f->shift = WSHIFT, f->ws = 1;
        i += len - 1;
    }
}
static void tcp(int v6, u32 ip, const u8 *ip6, const u8 *src6, const u8 *p, int n) {
    if (n < 20)
        return;
    int h = (p[12] >> 4) * 4, flags = p[13], port = get16(p + 2), local = get16(p);
    if (h < 20 || h > n)
        return;
    u32 seq = get32(p + 4), a = get32(p + 8);
    n -= h;
    int syn = (flags & (SYN | RST | ACK | FIN)) == SYN;
    Flow *f = lookup(v6, 6, ip, ip6, src6, port, local, syn);
    if (!f) {
        if (!(flags & RST)) {
            Flow tmp = {.v6 = v6, .ip = ip, .port = port, .local = local, .rcv = seq + n + !!(flags & SYN) + !!(flags & FIN)};
            if (v6)
                memcpy(tmp.ip6, ip6, 16), memcpy(tmp.src6, src6, 16);
            emit(&tmp, flags & ACK ? a : 0, flags & ACK ? RST : RST | ACK, 0, 0);
        }
        return;
    }
    if (syn && f->finack && f->closed) {
        drop(f);
        tcp(v6, ip, ip6, src6, p, n + h);
        return;
    }
    if (flags & RST) {
        if (!f->established || seq == f->rcv)
            drop(f);
        return;
    }
    if (syn && !f->established && !f->incoming) {
        if (!f->retry) {
            f->una = arc4random(), f->rcv = seq + 1, f->window = get16(p + 14);
            options(f, p, h);
        }
        if (!f->connecting)
            synack(f);
        return;
    }
    if (f->connecting || !(flags & ACK))
        return;
    if (!f->established) {
        if (f->incoming) {
            if ((flags & (SYN | ACK)) != (SYN | ACK) || a != f->una + 1)
                return;
            options(f, p, h);
            f->rcv = seq + 1, f->window = get16(p + 14); // RFC 7323: SYN|ACK window is unscaled
            f->established = 1, f->una = a, f->wl1 = seq + 1, f->wl2 = a;
            f->idle = host_ns() + 7200 * SEC;
        } else {
            if (a != f->una + 1 || seq != f->rcv)
                return;
            f->established = 1, f->una = a, f->wl1 = seq, f->wl2 = a;
        }
        f->retry = f->attempts = 0;
        wake();
    }
    s32 skip = f->rcv - seq, advance = a - f->una;
    if (skip < 0 || skip > n || (s32)(a - snd(f)) > 0 || flags & SYN) {
        emit(f, snd(f), ACK, 0, 0);
        return;
    }
    f->idle = host_ns() + 7200 * SEC;
    if (advance > 0) {
        int k = min(advance, f->sent);
        if (f->used == CAP)
            wake();
        f->start = (f->start + k) % CAP, f->used -= k, f->sent -= k;
        f->una = a, f->attempts = f->retry = f->dup = 0;
        if (advance > k)
            f->finack = 1;
    }
    int win = f->window;
    if (advance >= 0 && ((s32)(seq - f->wl1) > 0 || (seq == f->wl1 && (s32)(a - f->wl2) >= 0))) {
        f->wl1 = seq, f->wl2 = a;
        f->window = (u32)get16(p + 14) << f->scale;
    }
    // duplicate ACK: ack == una, no data, no FIN, window unchanged; dup is reset only by una advancing or retry()
    if (!n && !advance && !(flags & FIN) && f->window == win && f->sent) {
        NS(NS_DUPACK);
        if (++f->dup == 3) {
            int k = min(min(f->mss, f->sent), f->window);
            u8 wrap[1460], *d = f->data + f->start;
            if (f->start + k > CAP) {
                int j = CAP - f->start;
                memcpy(wrap, d, (size_t)j), memcpy(wrap + j, f->data, (size_t)(k - j)), d = wrap;
            }
            if (k > 0 && emit(f, f->una, ACK, d, k)) {
                NS(NS_FASTREXMIT);
                f->retry = 0;
                timer(f);
            }
        }
    }
    if (!f->shut && (n || (flags & FIN))) {
        int k = min(n - skip, space(f));
        if (k < n - skip)
            NS(NS_TRUNC);
        if (k && !forward(f, p + h + skip, k)) {
            abort_flow(f);
            return;
        }
        if ((flags & FIN) && k == n - skip && space(f))
            f->rcv++, f->shut = 1;
    }
    finish(f);
    u32 before = snd(f);
    pump(f);
    if ((n || (flags & FIN)) && before == snd(f)) {
        NS(NS_IMM_ACK);
        emit(f, before, ACK, 0, 0);
    }
}

static u8 *reassemble(u8 *ip, u8 *p, int *len) {
    u16 id = get16(ip + 4), flags = get16(ip + 6);
    int i = flags & 8191, n = *len, end = i * 8 + n;
    if (!n || end > 65515 || ((flags & 0x2000) && (n & 7)) || get32(ip + 12) != GUEST)
        return 0;
    struct Fragment *f = fragments + (id & 7);
    u64 now = host_ns();
    if (now >= f->until || id != f->id || f->dst != get32(ip + 16) || f->proto != ip[9]) {
        memset(f->map, 0, sizeof f->map);
        f->until = now + 15 * SEC, f->id = id, f->dst = get32(ip + 16), f->proto = ip[9];
        f->have = f->end = 0;
    }
    for (int j = i; j * 8 < end; j++) {
        if (f->map[j]) {
            f->until = 0;
            return 0;
        }
        f->map[j] = 1;
    }
    memcpy(f->data + i * 8, p, n);
    f->have += n;
    if (!(flags & 0x2000)) {
        if (f->end) {
            f->until = 0;
            return 0;
        }
        f->end = end;
    }
    if (f->end != f->have)
        return 0;
    f->until = 0;
    for (int j = 0; j * 8 < f->end; j++)
        if (!f->map[j])
            return 0;
    *len = f->end;
    return f->data;
}
static int nd_options(const u8 *p, int off, int rem, int want_type, const u8 **ll) {
    *ll = 0;
    while (off < rem) {
        if (off + 2 > rem)
            return 0;
        int olen = p[off + 1] * 8;
        if (!olen || off + olen > rem)
            return 0;
        if (p[off] == want_type && olen >= 8)
            *ll = p + off + 2;
        off += olen;
    }
    return 1;
}
static void icmp6(const u8 *eth_src, const u8 *ip, int ip_len, u8 *p, int rem) {
    if (rem < 4)
        return;
    const u8 *src = ip + 8, *dst = ip + 24;
    int type = p[0], code = p[1];
    if (type == 133) { // Router Solicitation
        if (code || rem < 8 || ip[7] != 255)
            return;
        const u8 *ll = 0;
        if (!nd_options(p, 8, rem, 1, &ll))
            return;
        if (is_zero(src, 16)) {
            if (ll)
                return;
            if (ip6_up < 0)
                ip6_rs_pending = 1, memcpy(ip6_rs_dst, all_nodes6, 16), ip6_rs_has_mac = 0;
            else
                send_ra(all_nodes6, 0);
        } else if (src[0] != 0xff) {
            memcpy(client, ll ? ll : eth_src, 6);
            guest6_add(src);
            if (ip6_up < 0)
                ip6_rs_pending = 1, memcpy(ip6_rs_dst, src, 16), memcpy(ip6_rs_mac, client, 6), ip6_rs_has_mac = 1;
            else
                send_ra(src, client);
        }
        return;
    }
    if (type == 135) { // Neighbor Solicitation (including DAD)
        if (code || rem < 24 || ip[7] != 255)
            return;
        const u8 *target = p + 8, *ll = 0;
        if (target[0] == 0xff || !nd_options(p, 24, rem, 1, &ll))
            return;
        if (is_zero(src, 16)) { // DAD: answer only if the target is ours
            if (ll)
                return;
            if (is_ours6(target))
                send_na(target, all_nodes6, 0, 0);
            else
                guest6_add(target);
            return;
        }
        if (src[0] == 0xff)
            return;
        memcpy(client, ll ? ll : eth_src, 6);
        guest6_add(src);
        if (is_ours6(target))
            send_na(target, src, client, 1);
        return;
    }
    if (type == 136) { // Neighbor Advertisement: learn the guest's addresses
        if (code || rem < 24 || ip[7] != 255)
            return;
        const u8 *target = p + 8, *ll = 0;
        if (target[0] == 0xff || !nd_options(p, 24, rem, 2, &ll))
            return;
        memcpy(client, ll ? ll : eth_src, 6);
        if (src[0] != 0xff)
            guest6_add(src);
        guest6_add(target);
        return;
    }
    if (type == 128) { // Echo Request
        if (code || rem < 8 || is_zero(src, 16) || src[0] == 0xff)
            return;
        memcpy(client, eth_src, 6);
        guest6_add(src);
        if (is_ours6(dst)) {
            p[0] = 129, p[1] = 0, put16(p + 2, 0);
            put16(p + 2, check(sum(pseudo6(dst, src, 58, rem), p, rem)));
            datagram6(dst, src, 58, p, rem, 64);
            return;
        }
        Flow *f = lookup(1, 58, 0, dst, src, 0, get16(p + 4), 1);
        if (!f) {
            icmp6_unreach(ip, ip_len, blocked6(dst) ? 1 : 0);
            return;
        }
        int r = send(f->fd, p, rem, 0);
        if (r < 0 && !again())
            drop(f);
        else
            f->idle = host_ns() + 60 * SEC;
    }
}
static void route6(u8 *b, int n) {
    if (!ip6_on() || n < 54)
        return;
    u8 *ip = b + 14;
    int plen = get16(ip + 4), proto = ip[6];
    if (ip[0] >> 4 != 6 || plen > n - 54)
        return;
    u8 *p = ip + 40;
    int rem = plen, hops = 0;
    while (proto == 0 || proto == 43 || proto == 60) {
        if (++hops > 8 || rem < 2)
            return;
        int next = p[0], hlen = (p[1] + 1) * 8;
        if (hlen > rem)
            return;
        if (proto == 43 && (rem < 4 || p[3] != 0)) // drop source-routed packets
            return;
        p += hlen, rem -= hlen, proto = next;
    }
    if (proto == 44) // drop fragments
        return;
    if (proto == 58) {
        icmp6(b + 6, ip, 40 + plen, p, rem);
        return;
    }
    const u8 *src = ip + 8, *dst = ip + 24;
    if (is_zero(src, 16) || src[0] == 0xff || (!guest6_known(src) && memcmp(src, prefix6, 8) && !is_ll6(src)))
        return;
    memcpy(client, b + 6, 6);
    guest6_add(src);
    if (proto == 6) {
        tcp(1, 0, dst, src, p, rem);
        return;
    }
    if (proto == 17) {
        if (rem < 8)
            return;
        int size = get16(p + 4);
        if (size < 8 || size > rem)
            return;
        Flow *f = lookup(1, 17, 0, dst, src, get16(p + 2), get16(p), 1);
        if (!f) {
            icmp6_unreach(ip, 40 + plen, blocked6(dst) ? 1 : 0);
            return;
        }
        int r = send(f->fd, p + 8, size - 8, 0);
        if (r < 0 && !again())
            drop(f);
        else
            f->idle = host_ns() + 60 * SEC;
    }
}
static void route(u8 *b, int n) {
    if (n >= 18 && get16(b + 12) == 0x8100) { // one VLAN tag: the link carries the inner packet
        u16 inner = get16(b + 16);
        if (inner != 0x800 && inner != 0x806 && !(ip6_on() && inner == 0x86dd))
            return;
        memmove(b + 12, b + 16, n - 16), n -= 4;
    }
    u16 etype = get16(b + 12);
    if (etype == 0x806) {
        arp(b, n);
        return;
    }
    if (etype == 0x86dd) {
        route6(b, n);
        return;
    }
    if (etype != 0x800 || n < 34)
        return;
    u8 *ip = b + 14;
    int h = (ip[0] & 15) * 4, len = get16(ip + 2), proto = ip[9];
    if (ip[0] >> 4 != 4 || h < 20 || len > n - 14 || len < h)
        return;
    u32 dst = get32(ip + 16);
    u8 *p = ip + h;
    n = len - h;
    if (get16(ip + 6) & 0x3fff)
        p = reassemble(ip, p, &n);
    if (!p || n < 8)
        return;
    if (proto == 17) {
        int size = get16(p + 4);
        if (size < 8 || size > n)
            return;
        n = size;
    }
    if (proto == 17 && get16(p) == 68 && get16(p + 2) == 67) {
        dhcp(p + 8, n - 8);
        return;
    }
    if (get32(ip + 12) != GUEST)
        return;
    memcpy(client, b + 6, 6);
    if (proto == 6) {
        tcp(0, dst, 0, 0, p, n);
        return;
    }
    Flow *f;
    if (proto == 17) {
        f = lookup(0, 17, dst, 0, 0, get16(p + 2), get16(p), 1);
        p += 8, n -= 8;
    } else if (proto == 1 && get16(p) == 0x800) {
        if (dst == GATE || dst == DNS) {
            put32(p, 0), put16(p + 2, check(sum(0, p, n)));
            datagram(dst, GUEST, 1, p, n);
            return;
        }
        f = lookup(0, 1, dst, 0, 0, 0, get16(p + 4), 1);
    } else
        return;
    if (f) {
        int r;
#ifdef NET_TEST
        if (f->peer.sin_family && f->uplink == net_test_datagram)
            r = send(f->uplink, p, n, 0);
        else
#endif
            r = f->peer.sin_family ? sendto(f->uplink, p, n, 0, (void *)&f->peer, sizeof f->peer) : send(f->fd, p, n, 0);
        if (r < 0 && !again())
            drop(f);
        else
            f->idle = host_ns() + 60 * SEC;
    }
}

/* ---- suspend ---- */
typedef struct {
    u32 ip;
    u16 port, local;
    u32 rcv, seq;
} RstRec;
typedef struct {
    u32 n;
    RstRec f[NFLOW];
} RstList;
typedef struct {
    u8 ip6[16], src6[16];
    u16 port, local;
    u32 rcv, seq;
} Rst6Rec;
typedef struct {
    u32 n;
    Rst6Rec f[NFLOW];
} Rst6List;
typedef struct {
    u32 n, fragid;
    u8 guest[NGUEST6][16];
} NetIp6;
static RstList rsts;
static Rst6List rsts6;
static void flush_rsts(void) {
    if (rsts.n) {
        int n = rsts.n;
        rsts.n = 0;
        for (int i = 0; i < n; i++) {
            RstRec *r = &rsts.f[i];
            Flow f = {.ip = r->ip, .port = r->port, .local = r->local, .rcv = r->rcv};
            emit(&f, r->seq, RST | ACK, 0, 0);
        }
    }
    if (rsts6.n) {
        int n = rsts6.n;
        rsts6.n = 0;
        for (int i = 0; i < n; i++) {
            Rst6Rec *r = &rsts6.f[i];
            Flow f = {.v6 = 1, .port = r->port, .local = r->local, .rcv = r->rcv};
            memcpy(f.ip6, r->ip6, 16), memcpy(f.src6, r->src6, 16);
            emit(&f, r->seq, RST | ACK, 0, 0);
        }
    }
}
/* ---- port forwarding: host listeners become flows to the guest ---- */
static Flow *freeslot(void) {
    for (Flow *f = flows; f < flows + NFLOW; f++)
        if (!f->proto)
            return f;
    return evict(0);
}
static u16 fwd_port(int proto, u16 local) {
    static u32 next = 49152;
    for (int tries = 0; tries < 16384; tries++) {
        u16 p = next++;
        if (next > 65535)
            next = 49152;
        if (p != 80 && !lookup(0, proto, GATE, 0, 0, p, local, 0))
            return p;
    }
    return 0;
}
static void accept_fwd(Fwd *l) {
    for (int k = 0; k < 32; k++) {
        int fd;
#ifdef NET_TEST
        // A socket pair can deliver a connected test endpoint when localhost bind is denied.
        if (l->fd == net_test_listener) {
            if (read(l->fd, &fd, sizeof fd) != sizeof fd)
                return;
        } else
#endif
            fd = accept(l->fd, 0, 0);
        if (fd < 0)
            return;
        int one = 1;
        if (nonblock(fd) || setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one)) {
            close(fd);
            continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        Flow *f = freeslot();
        u16 port = f ? fwd_port(6, l->guest) : 0;
        if (!f || !port) {
            close(fd);
            continue;
        }
        *f = (Flow){.ip = GATE, .port = port, .local = l->guest, .proto = 6, .fd = fd, .serial = ++serial,
                    .idle = host_ns() + 60 * SEC, .incoming = 1, .mss = 1460, .window = 1,
                    .ws = 1, .shift = WSHIFT, .una = arc4random()};
        synack(f);
    }
}
static void udp_fwd(Fwd *l) {
    u8 b[65536 + 8];
    for (int k = 0; k < 32; k++) {
        struct sockaddr_in a;
        socklen_t len = sizeof a;
        int n = recvfrom(l->fd, b + 8, 65536, 0, (void *)&a, &len);
        if (n < 0)
            return;
#ifdef NET_TEST
        if (l->fd == net_test_datagram)
            a = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons(12345)};
#endif
        if (n > 65507)
            continue;
        Flow *f = 0;
        for (Flow *x = flows; x < flows + NFLOW; x++)
            if (x->proto == 17 && x->ip == GATE && x->local == l->guest && x->peer.sin_family &&
                x->peer.sin_addr.s_addr == a.sin_addr.s_addr && x->peer.sin_port == a.sin_port) {
                f = x;
                break;
            }
        if (!f) {
            u16 port = fwd_port(17, l->guest);
            f = port ? freeslot() : 0;
            if (!f)
                continue;
            *f = (Flow){.ip = GATE, .port = port, .local = l->guest, .proto = 17, .fd = -1,
                        .uplink = l->fd, .peer = a, .serial = ++serial, .idle = host_ns() + 60 * SEC};
            wake();
        }
        f->idle = host_ns() + 60 * SEC;
        udp(GATE, GUEST, f->port, f->local, b, n);
    }
}

/* Only poll sleeps outside the device lock. Hand readiness back to a core
 * for DMA: ram_write's translated-code tracking is local to a core. */
static void *worker(void *arg) {
    (void)arg;
    struct pollfd p[NFLOW + NFWD + 1];
    u32 ids[NFLOW + NFWD + 1];
    Flow *map[NFLOW + NFWD + 1];
    Fwd *fmap[NFLOW + NFWD + 1];
    pc_lock();
    while (!stopping) {
        int n = 1;
        p[0] = (struct pollfd){pipes[0], POLLIN, 0};
        ids[0] = 0, map[0] = 0, fmap[0] = 0;
        u64 due = irq_due ? irq_due : ~0ull;
        if (!ready) {
            for (int k = 0; k < nfwd; k++) {
                if (fwd[k].fd < 0)
                    continue;
                ids[n] = 0, map[n] = 0, fmap[n] = &fwd[k];
                p[n++] = (struct pollfd){fwd[k].fd, POLLIN, 0};
            }
            for (Flow *f = flows; f < flows + NFLOW; f++) {
                if (!f->proto)
                    continue;
                if (f->idle < due)
                    due = f->idle;
                if (f->retry && f->retry < due)
                    due = f->retry;
                if (f->fd < 0)
                    continue;
                int events = f->connecting || f->queued ? POLLOUT : 0;
                if (f->proto != 6 || (f->established && !f->eof && f->used < CAP))
                    events |= POLLIN;
                if (events) {
                    ids[n] = f->serial, map[n] = f, fmap[n] = 0;
                    p[n++] = (struct pollfd){f->fd, events, 0};
                }
            }
        }
        u64 now = host_ns();
        int do_ip6_probe = 0;
#ifdef NET_TEST
        int (*route_fn)(void) = net_test_ip6_route;
        int ip6_probe_active = ip6_on() && route_fn != 0;
#else
        int ip6_probe_active = ip6_on();
#endif
        if (ip6_probe_active) {
            if (ip6_probe_due <= now)
                do_ip6_probe = 1, ip6_probe_due = now + IP6_PROBE_S * SEC;
            else if (ip6_probe_due < due)
                due = ip6_probe_due;
            if (ip6_ra_due && ip6_ra_due < due)
                due = ip6_ra_due;
        }
#ifndef NET_TEST
        int want = dns_want;
        dns_want = 0;
#else
        int want = 0;
#endif
        if (want || do_ip6_probe) {
            pc_unlock();
#ifndef NET_TEST
            struct sockaddr_storage list[NDNS];
            int got = want ? read_servers(list) : 0;
#endif
            u8 hlist[NHOST6][16];
            int hn = do_ip6_probe ? read_host6(hlist) : 0;
            int up = do_ip6_probe ? probe_ip6_route(
#ifdef NET_TEST
                route_fn
#endif
            ) : -1;
            pc_lock();
#ifndef NET_TEST
            if (want)
                apply_servers(list, got);
#endif
            if (do_ip6_probe && ip6_on() && (hn >= 0 || ip6_up >= 0)) { // not before the Mac's own addresses are known
                if (hn >= 0)
                    memcpy(host6, hlist, (size_t)hn * 16), host6_n = hn;
                if (ip6_up != up) {
                    int was = ip6_up;
                    ip6_up = up;
                    if (up)
                        ip6_ever_up = 1, ip6_down_ras = 0, ip6_ra_pending = 1, ready = 1, pc_kick();
                    else if (was > 0)
                        ip6_down_ras = IP6_DOWN_RAS, ip6_ra_pending = 1, ready = 1, pc_kick();
                    else if (ip6_rs_pending)
                        ready = 1, pc_kick();
                } else if (ip6_rs_pending)
                    ready = 1, pc_kick();
            }
            continue;
        }
        int ms = ready || due == ~0ull ? -1 : due <= now ? 0 : (due - now + 999999) / 1000000;
        waiting = 1;
        pc_unlock();
        int res = poll(p, n, ms);
        pc_lock();
        waiting = 0;
        if (res < 0)
            continue;
        if (!res)
            NS(NS_POLL_TIMEOUT);
        else
            NS(NS_POLL_READY);
        if (p[0].revents) {
            u8 b[64];
            while (read(pipes[0], b, sizeof b) > 0)
                ;
        }
        if (ready)
            continue;
        for (int i = 1; i < n; i++) {
            if (!p[i].revents)
                continue;
            if (fmap[i]) {
                fmap[i]->events |= p[i].revents;
                ready = 1;
            } else if (ids[i] == map[i]->serial)
                map[i]->events = p[i].revents, ready = 1;
        }
        if (ready || host_ns() >= due)
            ready = 1, pc_kick();
    }
    pc_unlock();
    return 0;
}
void net_poll(void) {
    u64 now = host_ns();
    flush_rsts();
    if (ready) {
        ready = 0;
        if (ip6_on() && ip6_up >= 0) {
            if (ip6_rs_pending) {
                ip6_rs_pending = 0;
                ip6_ra_pending = 0;
                if (ip6_up > 0)
                    ip6_ra_due = now + IP6_RA_S * SEC;
                if (link_up)
                    send_ra(ip6_rs_dst, ip6_rs_has_mac ? ip6_rs_mac : 0);
            } else if (ip6_ra_pending || (ip6_ra_due && now >= ip6_ra_due)) {
                ip6_ra_pending = 0;
                if (ip6_up > 0) {
                    ip6_ra_due = now + IP6_RA_S * SEC;
                    if (link_up)
                        send_ra(all_nodes6, 0);
                } else if (ip6_down_ras > 0) {
                    ip6_down_ras--;
                    ip6_ra_due = ip6_down_ras > 0 ? now + IP6_DOWN_RA_S * SEC : 0;
                    if (link_up)
                        send_ra(all_nodes6, 0);
                } else
                    ip6_ra_due = 0;
            }
        }
        for (int k = 0; k < nfwd; k++) {
            if (!fwd[k].events)
                continue;
            int events = fwd[k].events;
            fwd[k].events = 0;
            if (events & (POLLIN | POLLERR | POLLHUP)) {
                if (fwd[k].proto == 6)
                    accept_fwd(&fwd[k]);
                else
                    udp_fwd(&fwd[k]);
            }
        }
        for (Flow *f = flows; f < flows + NFLOW; f++) {
            if (!f->proto)
                continue;
            if (now >= f->idle) {
                drop(f);
                continue;
            }
            if (f->events) {
                int events = f->events;
                f->events = 0;
                if (f->proto == 6)
                    tcp_ready(f, events);
                else
                    packets(f);
            }
            if (f->retry && now >= f->retry)
                retry(f);
        }
        wake();
    }
    if (irq_due && now >= irq_due)
        interrupts();
}
typedef struct {
    u32 reg[NET_REGS / 4], index, table[5][4], pending, signaled, bits, spi;
    u16 ipid;
    int mode;
    u8 client[6];
} NetRegs;
typedef struct { u16 v[1024]; } NetNvm;
typedef struct { u16 phy[32], pages[128][16]; } NetPhy;
typedef struct { Tx tx[2]; } NetTx;
typedef struct { s64 next[5]; } NetIrq;
void net_save(Snap *s) {
    NetRegs r;
    memset(&r, 0, sizeof r);
    memcpy(r.reg, reg, sizeof reg), r.index = index_reg;
    memcpy(r.table, table, sizeof table);
    r.pending = pending, r.signaled = signaled, r.bits = bits, r.spi = spi;
    r.ipid = ipid, r.mode = mode, memcpy(r.client, client, sizeof client);
    SNAP_PUT(s, "net.regs", r);
    u32 lk = link_up;
    SNAP_PUT(s, "net.link", lk);
    NetNvm nv;
    memcpy(nv.v, nvm, sizeof nvm);
    SNAP_PUT(s, "net.nvm", nv);
    NetPhy p;
    memcpy(p.phy, phy, sizeof phy), memcpy(p.pages, pages, sizeof pages);
    SNAP_PUT(s, "net.phy", p);
    NetTx t;
    memcpy(t.tx, tx, sizeof tx);
    SNAP_PUT(s, "net.tx", t);
    NetIrq ir;
    u64 now = snap_clock;
    for (int k = 0; k < 5; k++)
        ir.next[k] = next_irq[k] && next_irq[k] > now ? (s64)(next_irq[k] - now) : 0;
    SNAP_PUT(s, "net.irqtime", ir);
    RstList rl;
    memset(&rl, 0, sizeof rl);
    Rst6List rl6;
    memset(&rl6, 0, sizeof rl6);
    for (Flow *f = flows; f < flows + NFLOW; f++) {
        if (f->proto != 6 || (!f->established && !f->retry))
            continue;
        if (!f->v6 && rl.n < NFLOW)
            rl.f[rl.n++] = (RstRec){.ip = f->ip, .port = f->port, .local = f->local, .rcv = f->rcv,
                .seq = f->established ? snd(f) : f->una + 1};
        else if (f->v6 && rl6.n < NFLOW) {
            Rst6Rec *r6 = &rl6.f[rl6.n++];
            memcpy(r6->ip6, f->ip6, 16), memcpy(r6->src6, f->src6, 16);
            r6->port = f->port, r6->local = f->local, r6->rcv = f->rcv;
            r6->seq = f->established ? snd(f) : f->una + 1;
        }
    }
    SNAP_PUT(s, "net.rst", rl);
    if (rl6.n)
        SNAP_PUT(s, "net.rst6", rl6);
    if (guest6_n || fragid6) {
        NetIp6 n6;
        memset(&n6, 0, sizeof n6);
        n6.n = guest6_n, n6.fragid = fragid6;
        memcpy(n6.guest, guest6, sizeof guest6);
        SNAP_PUT(s, "net.ip6", n6);
    }
}
static void fix_ring(int r) {
    R(r) &= ~15u;
    R(r + LEN) &= 0xfff80;
    u32 count = R(r + LEN) / 16;
    R(r + HEAD) = count ? R(r + HEAD) % count : 0;
    R(r + TAIL) = count ? R(r + TAIL) % count : 0;
}
void net_load(Snap *s) {
    net_reset();
    ipid = 0;
    memset(&rsts, 0, sizeof rsts);
    memset(&rsts6, 0, sizeof rsts6);
    NetRegs r;
    if (SNAP_GET(s, "net.regs", r)) {
        memcpy(reg, r.reg, sizeof reg), index_reg = r.index & ~3u;
        memcpy(table, r.table, sizeof table);
        pending = r.pending, signaled = r.signaled, bits = r.bits, spi = r.spi;
        ipid = r.ipid, mode = r.mode < 0 || r.mode > (net_82573() ? 1 : 2) ? 0 : r.mode, memcpy(client, r.client, sizeof client);
        for (int q = 0; q < 2; q++)
            fix_ring(RX + 256 * q), fix_ring(TX + 256 * q);
    }
    NetNvm nv;
    if (SNAP_GET(s, "net.nvm", nv))
        memcpy(nvm, nv.v, sizeof nvm);
    NetPhy p;
    if (SNAP_GET(s, "net.phy", p))
        memcpy(phy, p.phy, sizeof phy), memcpy(pages, p.pages, sizeof pages);
    u32 lk = 1;
    SNAP_GET(s, "net.link", lk);
    link_up = lk != 0;
    R(NIC_STATUS) = link_up ? R(NIC_STATUS) | 2 : R(NIC_STATUS) & ~2u;
    phy[1] = link_up ? phy[1] | 4 : phy[1] & ~4u;
    NetTx t;
    if (SNAP_GET(s, "net.tx", t)) {
        memcpy(tx, t.tx, sizeof tx);
        for (int q = 0; q < 2; q++)
            if (tx[q].n < 0 || tx[q].n > (int)sizeof tx[q].frame)
                tx[q] = (Tx){0};
    }
    NetIrq ir;
    if (SNAP_GET(s, "net.irqtime", ir)) {
        u64 now = snap_clock;
        for (int k = 0; k < 5; k++)
            next_irq[k] = ir.next[k] > 0 ? now + (u64)ir.next[k] : 0;
    }
    RstList rl;
    if (SNAP_GET(s, "net.rst", rl) && rl.n <= NFLOW)
        memcpy(rsts.f, rl.f, rl.n * sizeof *rl.f), rsts.n = rl.n;
    Rst6List rl6;
    if (ip6_on() && SNAP_GET(s, "net.rst6", rl6) && rl6.n <= NFLOW)
        memcpy(rsts6.f, rl6.f, rl6.n * sizeof *rl6.f), rsts6.n = rl6.n;
    NetIp6 n6;
    if (ip6_on() && SNAP_GET(s, "net.ip6", n6) && n6.n <= NGUEST6)
        guest6_n = n6.n, fragid6 = n6.fragid, memcpy(guest6, n6.guest, sizeof guest6);
    if (line)
        pc_irq(gsi, 0), line = 0;
    interrupts();
    if (rsts.n || rsts6.n)
        pc_kick();
}
#ifndef NET_TEST
static int read_servers(struct sockaddr_storage *list) { // the Mac's DNS servers; may block, so no lock held
    struct __res_state state = {0};
    union res_sockaddr_union ns[NDNS];
    memset(ns, 0, sizeof ns);
    memset(list, 0, NDNS * sizeof *list);
    int n = 0;
    if (!res_ninit(&state)) {
        int got = res_getservers(&state, ns, NDNS);
        for (int k = 0; k < got && k < NDNS; k++) {
            struct sockaddr_storage a;
            memset(&a, 0, sizeof a);
            memcpy(&a, &ns[k], sizeof ns[k] < sizeof a ? sizeof ns[k] : sizeof a);
            if (a.ss_family == AF_INET)
                a.ss_len = sizeof(struct sockaddr_in);
            else if (a.ss_family == AF_INET6)
                a.ss_len = sizeof(struct sockaddr_in6);
            else
                continue;
            list[n++] = a;
        }
        res_ndestroy(&state);
    }
    return n;
}
static void apply_servers(const struct sockaddr_storage *list, int n) { // under the lock
    if (!n)
        return;
    if (n == dns_n && !memcmp(list, dns_servers, n * sizeof *list))
        return; // unchanged: keep the server in use and the flows' record
    int keep = 0; // the server in use stays in use if it is still listed, so a refresh does not undo a failover
    for (int k = 0; k < n && dns_n; k++)
        if (list[k].ss_len == dns_servers[dns_cur % dns_n].ss_len &&
            !memcmp(&list[k], &dns_servers[dns_cur % dns_n], list[k].ss_len))
            keep = k;
    memset(dns_servers, 0, sizeof dns_servers);
    memcpy(dns_servers, list, n * sizeof *list), dns_n = n, dns_cur = keep;
    dns_pick(), dns_forget();
}
static void nameserver(void) {
    struct sockaddr_storage list[NDNS];
    apply_servers(list, read_servers(list));
}
#endif
static int listen_on(int proto, int port) {
#ifdef NET_TEST
    int endpoint = proto == 6 ? net_test_listener : net_test_datagram;
    if (endpoint >= 0)
        return nonblock(endpoint) ? -1 : endpoint;
#endif
    int fd = socket(AF_INET, proto == 6 ? SOCK_STREAM : SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    struct sockaddr_in a = {.sin_len = sizeof a, .sin_family = AF_INET, .sin_port = htons(port),
                            .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(fd, (void *)&a, sizeof a) || (proto == 6 && listen(fd, 16)) || nonblock(fd))
        return close(fd), -1;
    return fd;
}
static void setup_fwd(const char *s) {
    nfwd = 0;
    while (s && *s && nfwd < NFWD) {
        while (*s == ' ' || *s == '\t')
            s++;
        const char *end = strchr(s, ',');
        if (!end)
            end = s + strlen(s);
        int proto = 0, hp = 0, gp = 0;
        if (end - s > 4 && !strncmp(s, "tcp:", 4)) {
            proto = 6, s += 4;
        } else if (end - s > 4 && !strncmp(s, "udp:", 4)) {
            proto = 17, s += 4;
        }
        if (proto) {
            char b[64];
            int n = min((int)(end - s), (int)sizeof b - 1);
            memcpy(b, s, n), b[n] = 0;
            if (sscanf(b, "%d:%d", &hp, &gp) == 2 && hp > 0 && hp < 65536 && gp > 0 && gp < 65536) {
                int fd = listen_on(proto, hp);
                if (fd >= 0)
                    fwd[nfwd++] = (Fwd){.fd = fd, .proto = proto, .guest = gp};
                else
                    fprintf(stderr, "FWD %s:%d:%d: %s\n", proto == 6 ? "tcp" : "udp", hp, gp, strerror(errno));
            }
        }
        s = *end ? end + 1 : end;
    }
}
void net_init(CPU *c, u8 *config, int irq) {
    cpu = c, pci = config, gsi = irq;
    ip6_reset();
    nvm_fill();
#ifdef NET_TEST
    resolver.ss_family = AF_INET;
#else
    nameserver();
#endif
    struct rlimit rl;
    if (!getrlimit(RLIMIT_NOFILE, &rl) && rl.rlim_cur < 2048 && rl.rlim_max >= 2048) // an app starts with 256, a file per flow
        rl.rlim_cur = 2048, setrlimit(RLIMIT_NOFILE, &rl);
    stopping = ready = waiting = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pipes) || nonblock(pipes[0]) || nonblock(pipes[1]))
        fprintf(stderr, "net: socketpair: %s\n", strerror(errno)), exit(1);
    setup_fwd(getenv("FWD"));
    int err = pthread_create(&thread, 0, worker, 0);
    if (err)
        fprintf(stderr, "net: poll thread: %s\n", strerror(err)), exit(1);
}
void net_stop(void) {
    pc_lock();
    stopping = 1, wake();
    pc_unlock();
    pthread_join(thread, 0);
    pc_lock();
    for (int k = 0; k < nfwd; k++)
        if (fwd[k].fd >= 0)
            close(fwd[k].fd), fwd[k].fd = -1;
    nfwd = 0;
    disconnect();
    close(pipes[0]), close(pipes[1]);
    pc_unlock();
}
void net_stats_print(void) {
    fprintf(stderr, "net: tcp retry %llu resend %llu persist %llu synack %llu pump %llu fin %llu fastrexmit %llu dupack %llu rxstall %llu rxmiss %llu rxnodesc %llu polltimeout %llu pollready %llu timerarm %llu winblock %llu capfull %llu flushblock %llu fwdqueued %llu immack %llu trunc %llu tcpready %llu evicted %llu\n",
        (unsigned long long)net_stats[NS_RETRY_FIRE], (unsigned long long)net_stats[NS_RETRY_RESEND],
        (unsigned long long)net_stats[NS_RETRY_PERSIST], (unsigned long long)net_stats[NS_RETRY_SYNACK],
        (unsigned long long)net_stats[NS_RETRY_PUMP], (unsigned long long)net_stats[NS_RETRY_FIN],
        (unsigned long long)net_stats[NS_FASTREXMIT], (unsigned long long)net_stats[NS_DUPACK],
        (unsigned long long)net_stats[NS_PUMP_RXBLOCK], (unsigned long long)net_stats[NS_RXMISS],
        (unsigned long long)net_stats[NS_RXMISS_NODESC], (unsigned long long)net_stats[NS_POLL_TIMEOUT],
        (unsigned long long)net_stats[NS_POLL_READY], (unsigned long long)net_stats[NS_TIMER_ARM],
        (unsigned long long)net_stats[NS_PUMP_WINBLOCK], (unsigned long long)net_stats[NS_CAPFULL],
        (unsigned long long)net_stats[NS_FLUSH_BLOCK], (unsigned long long)net_stats[NS_FWD_QUEUED],
        (unsigned long long)net_stats[NS_IMM_ACK], (unsigned long long)net_stats[NS_TRUNC],
        (unsigned long long)net_stats[NS_TCPREADY], (unsigned long long)net_stats[NS_EVICT]);
}
