// SPDX-License-Identifier: GPL-3.0-only
// An IDE controller as in Intel's PIIX4 (8086:7111): two channels at the fixed PC addresses with IRQ 14 and 15, PIO and
// bus-master DMA. Included by q35.c. Machines started from a legacy BIOS have it in place of AHCI, since systems as old
// as Windows XP know nothing else. Each channel has one drive, the master: the disk on the first, the CD on the second.
enum { ERR = 1, DRQ = 8, DSC = 16, DRDY = 64 }; // status
typedef struct {
    u8 feat, nsect, lo, mid, hi, dev, st, err, ctl; // the task file
    u8 hob[4], multi, heads, spt, udma, mdma; // hob: the previous count and address bytes, for 48-bit commands
    u8 bmc, bms, irq, wr, atapi, dma;         // bus master command and status; the transfer's direction and kind
    u32 prd, cap, len, pos, end, block;       // d[pos..end) is what the data port moves before the next interrupt
    u8 *d;
    u64 lba;
} Ide;
static Ide ide[2];
#define IDE_PORT(i) (&port[i]) // port 0 the disk, port 1 the CD

static void ide_irq(int i, int on) {
    ide[i].irq = on;
    if (on)
        ide[i].bms |= 4;
    pc_irq(14 + i, on && !(ide[i].ctl & 2));
}
static void ide_done(int i, u8 st, u8 err) {
    Ide *e = &ide[i];
    e->st = st, e->err = err, e->pos = e->end = e->len = 0, e->dma = 0;
    if (e->atapi)
        e->nsect = 3; // command complete
    ide_irq(i, 1);
}
static void ide_fail(int i, u8 err) { ide_done(i, DRDY | DSC | ERR, err); }
static void ide_sign(int i) { // what the registers show after a reset: which kind of drive this is
    Ide *e = &ide[i];
    int cd = IDE_PORT(i)->cd;
    e->nsect = e->lo = 1, e->mid = cd ? 0x14 : 0, e->hi = cd ? 0xeb : 0, e->dev = 0, e->err = 1;
    e->st = cd ? 0 : DRDY | DSC, e->pos = e->end = e->len = 0, e->dma = e->atapi = 0;
}
static void ide_reset(void) {
    for (int i = 0; i < 2; i++) {
        u8 *d = ide[i].d;
        u32 cap = ide[i].cap;
        pc_irq(14 + i, 0);
        ide[i] = (Ide){.d = d, .cap = cap, .heads = 16, .spt = 63, .multi = 16, .bms = 0x20};
        ide_sign(i);
    }
}
static int ide_room(Ide *e, u64 n) {
    if (n > e->cap) {
        u8 *d = realloc(e->d, n);
        if (!d)
            return 0;
        e->d = d, e->cap = n;
    }
    return 1;
}
/* Offers the next block at the data port. For a packet the registers tell its length and direction. */
static void ide_block(int i, int irq) {
    Ide *e = &ide[i];
    u32 n = e->len - e->pos < e->block ? e->len - e->pos : e->block;
    e->end = e->pos + n;
    e->st = DRDY | DSC | DRQ;
    if (e->atapi)
        e->mid = n, e->hi = n >> 8, e->nsect = 2;
    if (irq)
        ide_irq(i, 1);
}
static int ide_store(int i, u32 from, u32 to) { // written sectors to the image
    Ide *e = &ide[i];
    if (pwrite(IDE_PORT(i)->fd, e->d + from, to - from, e->lba * 512 + from) != (s64)(to - from)) {
        fprintf(stderr, "q35: disk image: %s\n", strerror(errno));
        return 0;
    }
    atomic_fetch_add_explicit(&st_wr, to - from, memory_order_relaxed);
    return 1;
}
static void ide_dma(int i) { // when both the drive and the bus master have been started
    Ide *e = &ide[i];
    if (!e->dma || !(e->bmc & 1) || !(pd[IDE].c[4] & 4))
        return;
    u32 done = 0, at = e->prd;
    for (int k = 0; k < 8192 && done < e->len; k++, at += 8) {
        u8 r[8];
        dma(at, r, 8, 0);
        u32 n = get32(r + 4) & 0xfffe;
        n = n ? n : 65536;
        if (n > e->len - done)
            n = e->len - done;
        dma(get32(r) & ~1u, e->d + done, n, !e->wr);
        done += n;
        if (r[7] & 0x80)
            break;
    }
    e->bms &= ~1;
    if (done < e->len || (e->wr && !ide_store(i, 0, done))) { // a table too short for the command
        e->bms |= 2;
        ide_fail(i, 4);
    } else
        ide_done(i, DRDY | DSC, 0);
}
static void ide_start(int i, u32 len, int wr, int by_dma, u32 block) { // d holds len bytes for the guest, or waits for them
    Ide *e = &ide[i];
    e->pos = 0, e->len = len, e->wr = wr, e->block = block, e->err = 0;
    if ((e->dma = by_dma)) {
        e->st = DRDY | DSC | DRQ;
        ide_dma(i);
    } else
        ide_block(i, !wr);
}
static void ide_packet(int i) {
    Ide *e = &ide[i];
    u8 c[16] = {0};
    memcpy(c, e->d, 12);
    s64 n = packet(IDE_PORT(i), c);
    e->atapi = 1;
    if (n < 0) {
        ide_fail(i, IDE_PORT(i)->sense[0] << 4 | 4);
        return;
    }
    if (!n || !ide_room(e, n)) {
        n ? ide_fail(i, 4) : ide_done(i, DRDY | DSC, 0);
        return;
    }
    memcpy(e->d, buf, n);
    if (c[0] == 0x28 || c[0] == 0xa8)
        atomic_fetch_add_explicit(&st_rd, n, memory_order_relaxed);
    u32 lim = (e->mid | e->hi << 8) & 0xfffe;
    ide_start(i, n, 0, e->feat & 1, lim ? lim : 0xfffe);
}
static void ide_cmd(int i, u8 cmd) {
    Ide *e = &ide[i];
    Port *p = IDE_PORT(i);
    ide_irq(i, 0);
    if (e->dev & 16 && cmd != 0x90) // there is no slave
        return;
    int ext = cmd == 0x24 || cmd == 0x25 || cmd == 0x29 || cmd == 0x34 || cmd == 0x35 || cmd == 0x39 || cmd == 0x42;
    u64 n = e->nsect ? e->nsect : 256;
    if (ext) {
        e->lba = e->lo | e->mid << 8 | e->hi << 16 | (u64)e->hob[1] << 24 | (u64)e->hob[2] << 32 | (u64)e->hob[3] << 40;
        n = e->nsect | e->hob[0] << 8, n = n ? n : 65536;
    } else if (e->dev & 64)
        e->lba = e->lo | e->mid << 8 | e->hi << 16 | (e->dev & 15) << 24;
    else // cylinder, head, sector
        e->lba = ((u64)(e->mid | e->hi << 8) * e->heads + (e->dev & 15)) * e->spt + e->lo - 1;
    LOG(2, "ide %d command %02x lba %llx n %llx\n", i, cmd, e->lba, n);
    e->pos = e->end = e->len = 0, e->dma = 0, e->atapi = 0;
    int wr = 0, dm = 0, block = 512;
    switch (cmd) {
    case 0x08: // DEVICE RESET, for packet drives
        if (!p->cd)
            break;
        ide_sign(i);
        return;
    case 0x90:
        ide_sign(i);
        ide_irq(i, 1);
        return;
    case 0xa1: case 0xec: {
        if ((cmd == 0xa1) != p->cd) {
            if (p->cd)
                ide_sign(i);
            break;
        }
        if (!identify(p) || !ide_room(e, 512))
            break;
        memcpy(e->d, buf, 512);
        u16 *d = (u16 *)e->d;
        d[76] = 0, d[88] = 7 | e->udma << 8, d[63] = 7 | e->mdma << 8; // not SATA; Ultra DMA modes 0-2, as PIIX4 has
        d[59] = p->cd ? 0 : 0x100 | e->multi, d[93] = 0;
        d[105] = d[169] = 0;
        ide_start(i, 512, 0, 0, 512);
        return;
    }
    case 0xa0:
        if (!p->cd || !ide_room(e, 12))
            break;
        e->len = e->end = 12, e->st = DRDY | DSC | DRQ, e->nsect = 1, e->wr = 1, e->err = 0, e->atapi = 2; // now the packet
        return;
    case 0xc4: case 0x29: block = e->multi * 512; goto rw;
    case 0xc5: case 0x39: block = e->multi * 512, wr = 1; goto rw;
    case 0xca: case 0xcb: case 0x35: wr = 1; // fall through
    case 0xc8: case 0xc9: case 0x25: dm = 1; goto rw;
    case 0x30: case 0x31: case 0x34: wr = 1; // fall through
    case 0x20: case 0x21: case 0x24:
    rw:
        if (p->cd || p->fd < 0 || !block)
            break;
        if ((!ext && !(e->dev & 64) && !e->lo) || e->lba >= p->size / 512 || n > p->size / 512 - e->lba) {
            ide_fail(i, 0x10); // no such sector; cylinders count sectors from 1
            return;
        }
        if (!ide_room(e, n * 512))
            break;
        if (!wr) {
            u64 t = host_ns();
            if (pread(p->fd, e->d, n * 512, e->lba * 512) != (s64)(n * 512)) {
                ide_fail(i, 0x40);
                return;
            }
            disk_wait(host_ns() - t, n * 512);
            atomic_fetch_add_explicit(&st_rd, n * 512, memory_order_relaxed);
        }
        ide_start(i, n * 512, wr, dm, block);
        return;
    case 0xc6: // SET MULTIPLE MODE
        if (p->cd || e->nsect > 16 || (e->nsect & (e->nsect - 1)))
            break;
        e->multi = e->nsect;
        ide_done(i, DRDY | DSC, 0);
        return;
    case 0x91: // INITIALIZE DEVICE PARAMETERS
        if (p->cd || !e->nsect)
            break;
        e->heads = (e->dev & 15) + 1, e->spt = e->nsect;
        ide_done(i, DRDY | DSC, 0);
        return;
    case 0xef: // SET FEATURES
        if (e->feat == 3) {
            int m = e->nsect & 7;
            if (e->nsect >> 3 == 8 && m < 3)
                e->udma = 1 << m, e->mdma = 0;
            else if (e->nsect >> 3 == 4 && m < 3)
                e->mdma = 1 << m, e->udma = 0;
            else if (e->nsect >> 3 > 1)
                break;
        }
        ide_done(i, DRDY | DSC, 0);
        return;
    case 0xe7: case 0xea:
        if (!p->cd && !flush_fd(p->fd))
            break;
        ide_done(i, DRDY | DSC, 0);
        return;
    case 0xe5: e->nsect = 0xff; // fall through
    case 0x10: case 0x40: case 0x41: case 0x42: case 0x70: case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe6:
        ide_done(i, DRDY | DSC, 0);
        return;
    }
    LOG(1, "ide %d: command %02x refused\n", i, cmd);
    ide_fail(i, 4);
}
static u64 ide_data(int i, int n, int wr, u64 v) {
    Ide *e = &ide[i];
    if (!(e->st & DRQ) || e->dma || wr != e->wr || e->dev & 16)
        return 0;
    u64 r = 0;
    for (int k = 0; k < n && e->pos < e->end; k++, e->pos++)
        if (wr)
            e->d[e->pos] = v >> k * 8;
        else
            r |= (u64)e->d[e->pos] << k * 8;
    if (e->pos < e->end)
        return r;
    if (e->atapi == 2) {
        ide_packet(i);
        return r;
    }
    if (wr) { // the block is on the disk before its interrupt says so
        u32 n0 = e->pos % e->block ? e->pos % e->block : e->block;
        if (!ide_store(i, e->pos - n0, e->pos)) {
            ide_fail(i, 0x40);
            return r;
        }
    }
    if (e->pos < e->len)
        ide_block(i, 1);
    else if (wr || e->atapi)
        ide_done(i, DRDY | DSC, 0);
    else
        e->st = DRDY | DSC; // a read's last interrupt came with its last block
    return r;
}
/* 1: the port is ours. */
static int ide_io(u32 p, int n, int wr, u64 *v) {
    u32 b = bar(&pd[IDE], 4);
    if (b && p - b < 16) { // the bus master
        u32 r = p - b & 7, x = 0;
        int i = (p - b) >> 3;
        Ide *e = &ide[i];
        if (wr) {
            x = (u32)*v;
            for (int k = n - 1; k >= 0; k--) { // the command byte last: it may start and finish the transfer
                u32 at = r + k, y = x >> k * 8 & 255;
                if (at >= 4 && at < 8)
                    e->prd = ((e->prd & ~(255u << (at - 4) * 8)) | y << (at - 4) * 8) & ~3u;
                else if (at == 2)
                    e->bms = (e->bms & (1 | (~y & 6))) | (y & 0x60);
                else if (!at) {
                    int go = y & 1 && !(e->bmc & 1);
                    e->bmc = y & 9;
                    if (go)
                        e->bms |= 1, ide_dma(i);
                    else if (!(y & 1))
                        e->bms &= ~1;
                }
            }
        } else {
            u8 all[8] = {e->bmc, 0, e->bms};
            put32(all + 4, e->prd);
            *v = 0;
            memcpy(v, all + r, n < (int)(8 - r) ? n : (int)(8 - r));
        }
        return 1;
    }
    int i = (p & ~7u) == 0x1f0 || p == 0x3f6 ? 0 : (p & ~7u) == 0x170 || p == 0x376 ? 1 : -1;
    if (i < 0)
        return 0;
    Ide *e = &ide[i];
    int there = IDE_PORT(i)->cd || IDE_PORT(i)->fd >= 0, r = p < 0x300 ? p & 7 : 8;
    if (!there) { // nothing pulls the lines
        if (!wr)
            *v = r == 7 || r == 8 ? 0x7f : 0xff;
        return 1;
    }
    if (!r) {
        *v = ide_data(i, n, wr, *v);
        return 1;
    }
    if (n > 1) { // several registers at once, one after the other
        u64 all = 0;
        for (int k = 0; k < n; k++) {
            u64 y = wr ? *v >> k * 8 & 255 : 255;
            if (r + k < 8 || !k)
                ide_io(p + k, 1, wr, &y);
            all |= y << k * 8;
        }
        if (!wr)
            *v = all;
        return 1;
    }
    u8 x = *v;
    if (wr) {
        if (r < 8)
            e->ctl &= 0x7f; // any register write shows the current bytes again
        switch (r) {
        case 1: e->feat = x; break;
        case 2: e->hob[0] = e->nsect, e->nsect = x; break;
        case 3: e->hob[1] = e->lo, e->lo = x; break;
        case 4: e->hob[2] = e->mid, e->mid = x; break;
        case 5: e->hob[3] = e->hi, e->hi = x; break;
        case 6: e->dev = x; break;
        case 7: ide_cmd(i, x); break;
        case 8: {
            u8 was = e->ctl;
            e->ctl = x;
            if (x & 4 && !(was & 4))
                e->st = 0x80, e->irq = 0; // busy while the reset is held
            else if (was & 4 && !(x & 4))
                ide_sign(i);
            pc_irq(14 + i, e->irq && !(x & 2));
        }
        }
        return 1;
    }
    int slave = e->dev & 16, hob = e->ctl & 0x80;
    switch (r) {
    case 1: x = slave ? 0 : e->err; break;
    case 2: x = hob ? e->hob[0] : e->nsect; break;
    case 3: x = hob ? e->hob[1] : e->lo; break;
    case 4: x = hob ? e->hob[2] : e->mid; break;
    case 5: x = hob ? e->hob[3] : e->hi; break;
    case 6: x = e->dev | 0xa0; break;
    case 7:
        x = slave ? 0 : e->st;
        if (!slave)
            ide_irq(i, 0);
        break;
    case 8: x = slave ? 0 : e->st; break; // the same, but the interrupt stays
    }
    *v = x;
    return 1;
}
