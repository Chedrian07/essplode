// SPDX-License-Identifier: GPL-3.0-only
// 2D-only virtio-gpu PCI device, written fresh from the OASIS VIRTIO 1.2 specification
// (sections "Virtio Over PCI Bus" and "GPU Device").
//
// PCI identity: vendor 0x1af4, device 0x1050, subsystem 0x1af4:0x1100, class 0x038000, rev 1.
// Single 16 KiB memory BAR (BAR4):
//   0x0000 .. 0x003f  common configuration (virtio_pci_common_cfg)
//   0x0100 .. 0x0103  ISR status (read-to-clear)
//   0x0200 .. 0x020f  device configuration (virtio_gpu_config)
//   0x1000 .. 0x1fff  notify area (multiplier 4: queue 0 at 0x1000, queue 1 at 0x1004)
//   0x2000 .. 0x203f  MSI-X table (4 entries)
//   0x3000 .. 0x3007  MSI-X PBA
#include "vgpu.h"
#include "snap.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
// VGPU_STAT=1 or SF_FRAMESTAT=1: once a second, how many transfers and flushes the guest sent and what they cost us on its vCPU
static struct { u64 since, transfers, tbytes, tns, flushes, publishes, pns, last_flush, fgap_sum, fgap_max, fgap_n; } vs;
static int vs_on = -1;
static u64 vs_now(void) {
    if (vs_on < 0) {
        const char *a = getenv("VGPU_STAT"), *b = getenv("SF_FRAMESTAT");
        vs_on = (a && *a == '1') || (b && *b == '1');
    }
    return vs_on ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0; // no clock reads unless asked
}
static void vs_tick(void) {
    if (vs_on < 1) return;
    u64 now = vs_now();
    if (!vs.since) vs.since = now;
    if (now - vs.since < 1000000000ull) return;
    double avg_gap = vs.fgap_n ? (vs.fgap_sum / (double)vs.fgap_n) / 1e6 : 0;
    fprintf(stderr, "vgpu: %llu transfers (%.1f MB, %.1f ms), %llu flushes, %llu frames published (%.1f ms, flush gap avg %.1f max %.1f ms)\n",
        vs.transfers, vs.tbytes / 1e6, vs.tns / 1e6, vs.flushes, vs.publishes, vs.pns / 1e6, avg_gap, vs.fgap_max / 1e6);
    u64 keep = now, last_f = vs.last_flush;
    memset(&vs, 0, sizeof vs);
    vs.since = keep, vs.last_flush = last_f;
}

static int log_; // VGPU_LOG=1
#define LOG(...) do { if (log_) fprintf(stderr, "vgpu: " __VA_ARGS__); } while (0)

static u16 get16(const void *p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 get32(const void *p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 get64(const void *p) { u64 v; memcpy(&v, p, 8); return v; }
static void put16(void *p, u16 v) { memcpy(p, &v, 2); }
static void put32(void *p, u32 v) { memcpy(p, &v, 4); }
static void put64(void *p, u64 v) { memcpy(p, &v, 8); }

/* ---- BAR4 regions ---- */
enum {
    OFF_COMMON = 0x0000, LEN_COMMON = 0x0040,
    OFF_ISR    = 0x0100, LEN_ISR    = 0x0004,
    OFF_DEVICE = 0x0200, LEN_DEVICE = 0x0010,
    OFF_NOTIFY = 0x1000, LEN_NOTIFY = 0x1000,
    OFF_MSIX_T = 0x2000, LEN_MSIX_T = 0x0040,
    OFF_MSIX_P = 0x3000, LEN_MSIX_P = 0x0008,
    MSIX_VECS  = 4,
    MSIX_NO_VECTOR = 0xffff,
};

/* ---- Virtio status & features (VIRTIO 1.2 §2.1, §2.2, §5.7.3) ---- */
enum {
    STATUS_ACK         = 1,
    STATUS_DRIVER      = 2,
    STATUS_DRIVER_OK   = 4,
    STATUS_FEATURES_OK = 8,
    STATUS_FAILED      = 128,
    ISR_QUEUE          = 1,
    ISR_CONFIG         = 2,
    VRING_DESC_F_NEXT     = 1,
    VRING_DESC_F_WRITE    = 2,
    VRING_DESC_F_INDIRECT = 4,
    VRING_AVAIL_F_NO_INTERRUPT = 1,
};

#define VIRTIO_GPU_F_EDID   (1ull << 1)
#define VIRTIO_F_VERSION_1  (1ull << 32)
#define OFFERED_FEATURES    (VIRTIO_GPU_F_EDID | VIRTIO_F_VERSION_1)

/* ---- Virtio GPU config & protocol constants (VIRTIO 1.2 §5.7.4, §5.7.6) ---- */
enum {
    VIRTIO_GPU_EVENT_DISPLAY = 1u << 0,
    VIRTIO_GPU_FLAG_FENCE    = 1u << 0,
    VIRTIO_GPU_MAX_SCANOUTS  = 16,

    CMD_GET_DISPLAY_INFO         = 0x0100,
    CMD_RESOURCE_CREATE_2D       = 0x0101,
    CMD_RESOURCE_UNREF           = 0x0102,
    CMD_SET_SCANOUT              = 0x0103,
    CMD_RESOURCE_FLUSH           = 0x0104,
    CMD_TRANSFER_TO_HOST_2D      = 0x0105,
    CMD_RESOURCE_ATTACH_BACKING  = 0x0106,
    CMD_RESOURCE_DETACH_BACKING  = 0x0107,
    CMD_GET_EDID                 = 0x010a,
    CMD_UPDATE_CURSOR            = 0x0300,
    CMD_MOVE_CURSOR              = 0x0301,

    RESP_OK_NODATA               = 0x1100,
    RESP_OK_DISPLAY_INFO         = 0x1101,
    RESP_OK_EDID                 = 0x1104,
    RESP_ERR_UNSPEC              = 0x1200,
    RESP_ERR_OUT_OF_MEMORY       = 0x1201,
    RESP_ERR_INVALID_SCANOUT_ID  = 0x1202,
    RESP_ERR_INVALID_RESOURCE_ID = 0x1203,
    RESP_ERR_INVALID_PARAMETER   = 0x1205,

    FMT_B8G8R8A8_UNORM = 1,
    FMT_B8G8R8X8_UNORM = 2,
    FMT_A8R8G8B8_UNORM = 3,
    FMT_X8R8G8B8_UNORM = 4,
    FMT_R8G8B8A8_UNORM = 67,
    FMT_X8B8G8R8_UNORM = 68,
    FMT_A8B8G8R8_UNORM = 121,
    FMT_R8G8B8X8_UNORM = 134,
};

/* ---- Limits ---- */
enum {
    NQUEUES         = 2,
    QUEUE_CONTROL   = 0,
    QUEUE_CURSOR    = 1,
    QUEUE_MAX_SIZE  = 64,
    MAX_DESCS       = 1024,
    MAX_RESOURCES   = 256,
    MAX_DIM         = 4096,
    MAX_CURSOR_DIM  = 64,
    MAX_BACKING     = 16384, // 64 MiB at 4 KiB pages
    MAX_TOTAL_BYTES = 256u * 1024u * 1024u,
    MAX_MMAP_RES    = 8,     // cap 64 MiB VA reservations for zero-copy scanouts
};

typedef struct { u64 addr; u32 len; } BackingEntry;
typedef struct {
    u32 id, format, w, h;
    u64 gen;
    u8 *data; // w * h * 4 bytes, host copy in guest's format
    int is_mmap;      // 1: MAX_DIM*MAX_DIM*4 mmap buffer (eligible for zero-copy scanout swap)
    int swapped_from; // >=0: current pixels live in scan_buf[swapped_from]; -1: in data
    u32 last_scan_h;  // height last published from this resource (e.g. 800 when llvmpipe pads h to 832)
    BackingEntry *backing;
    u32 nr_backing;
    u64 backing_bytes;
} Resource;

typedef struct {
    u16 size, msix_vec, enable, last_avail, used_idx;
    u64 desc, avail, used;
} Virtq;

typedef struct { u64 addr; u32 data, ctrl; } MsixEntry;

static CPU *cpu;

/* Device state (CPU thread under pc_lock) */
static u32 dev_feat_sel, drv_feat_sel;
static u64 drv_feat;
static u16 cfg_msix_vec, queue_sel;
static u8 dev_status, cfg_gen, isr;
static _Atomic int driver_ok;
static u32 events_read;
static _Atomic int display_event_due;
static Virtq vq[NQUEUES];
static MsixEntry msix[MSIX_VECS];
static u64 msix_pba;

static Resource resources[MAX_RESOURCES];
static u64 total_res_bytes;
static int mmap_res_count;

static u32 scan_res_id, scan_rx, scan_ry, scan_rw, scan_rh;
static u32 cur_res_id;
static u64 cur_res_gen;

/* Shared display/cursor front buffers protected by vgpu_mu (never held across guest DMA). */
static pthread_mutex_t vgpu_mu = PTHREAD_MUTEX_INITIALIZER;
/* Readers (the window, the control thread) get a pointer into a slot and use it after the lock is dropped, so a
   slot is never freed, never moved, and never written while it is the front one or a reader's pin. Each reader
   thread pins the slot it was last given until its next call; with NREADERS pins plus the front, a free slot always
   exists. Screen slots are fixed MAX_DIM x MAX_DIM reservations (touched pages only cost memory). */
enum { NREADERS = 4, NSLOTS = NREADERS + 3 };
static struct {
    pthread_t t;
    int used, scan, cur; // pinned slots, -1 for none
} readers[NREADERS];
static u8 *scan_buf[NSLOTS];
static int scan_front = -1, scan_active;
static int scan_w, scan_h, scan_pitch;
static u64 scan_seq, scan_flush_ns;

static u8 cur_buf[NSLOTS][MAX_CURSOR_DIM * MAX_CURSOR_DIM * 4];
static int cur_slot = -1, cur_on, cur_w, cur_h, cur_hot_x, cur_hot_y, cur_x, cur_y;
static u32 cur_serial;

static pthread_key_t reader_key;
static pthread_once_t reader_once = PTHREAD_ONCE_INIT;
static void reader_gone(void *e) { // a reader thread exits (a control "watch"): its entry and pins are free again
    pthread_mutex_lock(&vgpu_mu);
    int i = (int)((intptr_t)e - 1);
    readers[i].used = 0;
    readers[i].scan = readers[i].cur = -1;
    pthread_mutex_unlock(&vgpu_mu);
}
static void reader_key_make(void) { pthread_key_create(&reader_key, reader_gone); }
static int reader_index(void) { // vgpu_mu held; -1 if every entry is taken
    pthread_once(&reader_once, reader_key_make);
    pthread_t me = pthread_self();
    for (int i = 0; i < NREADERS; i++)
        if (readers[i].used && pthread_equal(readers[i].t, me))
            return i;
    for (int i = 0; i < NREADERS; i++)
        if (!readers[i].used) {
            readers[i].used = 1;
            readers[i].t = me;
            readers[i].scan = readers[i].cur = -1;
            pthread_setspecific(reader_key, (void *)(intptr_t)(i + 1));
            return i;
        }
    return -1;
}
static int free_slot(int front, int cur) { // vgpu_mu held: a slot that is neither the front nor pinned
    int fallback = -1;
    for (int k = 0; k < NSLOTS; k++) {
        if (k == front)
            continue;
        int pinned = 0;
        for (int i = 0; i < NREADERS; i++)
            if (readers[i].used && (cur ? readers[i].cur : readers[i].scan) == k)
                pinned = 1;
        if (pinned)
            continue;
        if (cur)
            return k;
        int owned = 0;
        for (int i = 0; i < MAX_RESOURCES; i++)
            if (resources[i].id && resources[i].swapped_from == k) {
                owned = 1;
                break;
            }
        if (!owned)
            return k;
        if (fallback < 0)
            fallback = k;
    }
    return fallback; // cannot be -1: NREADERS pins and one front leave a slot
}

/* ---- Guest RAM helpers (matches src/xhci.c) ---- */
static int gpa_ok(u64 a, u64 n) {
    if (!cpu || !n || a > ~0ull - n)
        return 0;
    if (a + n <= cpu->ramsize)
        return 1;
    if (a >= (1ull << 32) && (a - (1ull << 32)) <= cpu->hi_size && n <= cpu->hi_size - (a - (1ull << 32)))
        return 1;
    return 0;
}
static int rdma(u64 a, void *b, u32 n) {
    if (!gpa_ok(a, n))
        return 0;
    memcpy(b, cpu->ram + a, n);
    return 1;
}
static int wrma(u64 a, const void *b, u32 n) {
    if (!gpa_ok(a, n))
        return 0;
    while (n) {
        u32 k = 4096 - (a & 4095);
        if (k > n) k = n;
        ram_write(cpu, a, b, k);
        a += k, b = (const u8 *)b + k, n -= k;
    }
    return 1;
}

/* ---- Interrupts (MSI-X with INTx fallback) ---- */
static void msix_fire(u16 vec) {
    if (vec >= MSIX_VECS)
        return;
    int st = vgpu_msix_state();
    if (!(st & 1))
        return;
    if ((st & 2) || (msix[vec].ctrl & 1)) {
        msix_pba |= 1ull << vec;
        return;
    }
    msix_pba &= ~(1ull << vec);
    if (msix[vec].addr)
        vgpu_msi(msix[vec].addr, msix[vec].data);
}
static void raise_irq(u8 isr_bit, u16 vec) {
    int st = vgpu_msix_state();
    if (st & 1) {
        if (vec != MSIX_NO_VECTOR && vec < MSIX_VECS)
            msix_fire(vec);
    } else {
        isr |= isr_bit;
        vgpu_irq(1);
    }
}
void vgpu_msix_check(void) {
    int st = vgpu_msix_state();
    if (!(st & 1))
        return;
    if (isr) {
        isr = 0;
        vgpu_irq(0);
    }
    if (st & 2)
        return;
    for (int i = 0; i < MSIX_VECS; i++) {
        if ((msix_pba & (1ull << i)) && !(msix[i].ctrl & 1))
            msix_fire((u16)i);
    }
}

/* ---- Pixel format helpers ---- */
static int fmt_supported(u32 fmt) {
    switch (fmt) {
    case FMT_B8G8R8A8_UNORM:
    case FMT_B8G8R8X8_UNORM:
    case FMT_A8R8G8B8_UNORM:
    case FMT_X8R8G8B8_UNORM:
    case FMT_R8G8B8A8_UNORM:
    case FMT_X8B8G8R8_UNORM:
    case FMT_A8B8G8R8_UNORM:
    case FMT_R8G8B8X8_UNORM:
        return 1;
    default:
        return 0;
    }
}
static int fmt_has_alpha(u32 fmt) {
    return fmt == FMT_B8G8R8A8_UNORM || fmt == FMT_A8R8G8B8_UNORM ||
           fmt == FMT_R8G8B8A8_UNORM || fmt == FMT_A8B8G8R8_UNORM;
}
// Convert one pixel from guest format into [B, G, R, A] (A=255 for X formats).
static void pixel_to_bgra(u32 fmt, const u8 *s, u8 *d) {
    u8 b, g, r, a = 255;
    switch (fmt) {
    case FMT_B8G8R8A8_UNORM: b = s[0]; g = s[1]; r = s[2]; a = s[3]; break;
    case FMT_B8G8R8X8_UNORM: b = s[0]; g = s[1]; r = s[2]; break;
    case FMT_A8R8G8B8_UNORM: a = s[0]; r = s[1]; g = s[2]; b = s[3]; break;
    case FMT_X8R8G8B8_UNORM: r = s[1]; g = s[2]; b = s[3]; break;
    case FMT_R8G8B8A8_UNORM: r = s[0]; g = s[1]; b = s[2]; a = s[3]; break;
    case FMT_X8B8G8R8_UNORM: b = s[1]; g = s[2]; r = s[3]; break;
    case FMT_A8B8G8R8_UNORM: a = s[0]; b = s[1]; g = s[2]; r = s[3]; break;
    case FMT_R8G8B8X8_UNORM: r = s[0]; g = s[1]; b = s[2]; break;
    default: b = g = r = 0; break;
    }
    d[0] = b; d[1] = g; d[2] = r; d[3] = a;
}

// Convert a cursor image into premultiplied BGRA. If any pixel has a color channel
// greater than its alpha channel, treat the image as straight alpha and premultiply.
// A cursor always carries alpha in its padding byte: Linux makes every dumb buffer, the cursor's too, as XRGB8888
// (B8G8R8X8) while the cursor plane's framebuffer is ARGB8888. Reading X as opaque gave a black box round the pointer.
static u32 cursor_format(u32 fmt) {
    switch (fmt) {
    case FMT_B8G8R8X8_UNORM: return FMT_B8G8R8A8_UNORM;
    case FMT_X8R8G8B8_UNORM: return FMT_A8R8G8B8_UNORM;
    case FMT_X8B8G8R8_UNORM: return FMT_A8B8G8R8_UNORM;
    case FMT_R8G8B8X8_UNORM: return FMT_R8G8B8A8_UNORM;
    default: return fmt;
    }
}
static void cursor_convert(const Resource *res, u8 *dst) {
    u32 n = res->w * res->h;
    int straight = 0;
    u32 fmt = cursor_format(res->format);
    int has_a = fmt_has_alpha(fmt);
    for (u32 i = 0; i < n; i++) {
        u8 px[4];
        pixel_to_bgra(fmt, res->data + i * 4, px);
        if (has_a && (px[0] > px[3] || px[1] > px[3] || px[2] > px[3]))
            straight = 1;
        memcpy(dst + i * 4, px, 4);
    }
    if (straight) {
        for (u32 i = 0; i < n; i++) {
            u8 *px = dst + i * 4;
            u32 a = px[3];
            if (a == 0) {
                px[0] = px[1] = px[2] = 0;
            } else if (a < 255) {
                px[0] = (u8)((px[0] * a + 127) / 255);
                px[1] = (u8)((px[1] * a + 127) / 255);
                px[2] = (u8)((px[2] * a + 127) / 255);
            }
        }
    }
}

/* ---- Resource management ---- */
static Resource *res_find(u32 id) {
    if (!id)
        return NULL;
    for (int i = 0; i < MAX_RESOURCES; i++)
        if (resources[i].id == id)
            return &resources[i];
    return NULL;
}
static void res_detach(Resource *r) {
    free(r->backing);
    r->backing = NULL;
    r->nr_backing = 0;
    r->backing_bytes = 0;
}
static void res_materialize(Resource *r) {
    if (!r || r->swapped_from < 0)
        return;
    int slot = r->swapped_from;
    if (slot < NSLOTS && scan_buf[slot])
        memcpy(r->data, scan_buf[slot], (size_t)r->w * r->h * 4);
    r->swapped_from = -1;
}
static void slot_detach_owner(int slot) {
    for (int i = 0; i < MAX_RESOURCES; i++)
        if (resources[i].id && resources[i].swapped_from == slot)
            res_materialize(&resources[i]);
}
static u8 *res_alloc_data(u32 w, u32 h, u32 fmt, int *is_mmap) {
    u64 bytes = (u64)w * h * 4;
    int want_mmap = (w >= 640 && h >= 480 && mmap_res_count < MAX_MMAP_RES &&
                     (fmt == FMT_B8G8R8X8_UNORM || fmt == FMT_B8G8R8A8_UNORM));
    if (want_mmap) {
        void *m = mmap(NULL, (size_t)MAX_DIM * MAX_DIM * 4, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (m != MAP_FAILED) {
            mmap_res_count++;
            *is_mmap = 1;
            return m;
        }
    }
    *is_mmap = 0;
    return calloc(1, (size_t)bytes);
}
static void res_free(Resource *r) {
    if (!r->id)
        return;
    u64 bytes = (u64)r->w * r->h * 4;
    if (total_res_bytes >= bytes)
        total_res_bytes -= bytes;
    else
        total_res_bytes = 0;
    res_detach(r);
    if (r->data) {
        if (r->is_mmap) {
            munmap(r->data, (size_t)MAX_DIM * MAX_DIM * 4);
            if (mmap_res_count > 0)
                mmap_res_count--;
        } else {
            free(r->data);
        }
    }
    memset(r, 0, sizeof *r);
    r->swapped_from = -1;
}
static void res_free_all(void) {
    for (int i = 0; i < MAX_RESOURCES; i++)
        res_free(&resources[i]);
    total_res_bytes = 0;
}

typedef struct { u32 i; u64 base; } BackingCursor;
static int backing_read(const Resource *r, BackingCursor *c, u64 off, u8 *dst, u64 len) {
    if (!r->backing || !len)
        return len == 0;
    if (off > r->backing_bytes || len > r->backing_bytes - off)
        return 0;
    if (off < c->base) {
        c->i = 0;
        c->base = 0;
    }
    while (c->i < r->nr_backing && c->base + r->backing[c->i].len <= off) {
        c->base += r->backing[c->i].len;
        c->i++;
    }
    u32 i = c->i;
    u64 cur = c->base, rem = len;
    u8 *ram = cpu ? cpu->ram : NULL;
    if (!ram)
        return 0;
    while (rem > 0 && i < r->nr_backing) {
        u64 skip = off > cur ? off - cur : 0;
        u64 avail = r->backing[i].len - skip;
        u64 take = rem < avail ? rem : avail;
        // Backing entries are validated with gpa_ok() on attach and restore.
        memcpy(dst, ram + r->backing[i].addr + skip, (size_t)take);
        dst += take;
        rem -= take;
        if (take == avail) {
            cur += r->backing[i].len;
            i++;
        }
    }
    c->i = i;
    c->base = cur;
    return rem == 0;
}

/* ---- Descriptor chain helper ---- */
typedef struct { u64 addr; u32 len; } IoVec;
typedef struct {
    IoVec in[MAX_DESCS];   // device-readable
    IoVec out[MAX_DESCS];  // device-writable
    int nin, nout;
    u64 in_total, out_total;
    int in_idx, out_idx;
    u32 in_off, out_off;
} Chain;

static int chain_read(Chain *ch, void *dst, u32 n) {
    u8 *p = dst;
    while (n > 0) {
        while (ch->in_idx < ch->nin && ch->in_off >= ch->in[ch->in_idx].len) {
            ch->in_idx++;
            ch->in_off = 0;
        }
        if (ch->in_idx >= ch->nin)
            return 0;
        u32 avail = ch->in[ch->in_idx].len - ch->in_off;
        u32 take = n < avail ? n : avail;
        if (!rdma(ch->in[ch->in_idx].addr + ch->in_off, p, take))
            return 0;
        ch->in_off += take;
        p += take;
        n -= take;
    }
    return 1;
}
static u32 chain_write(Chain *ch, const void *src, u32 n) {
    const u8 *p = src;
    u32 written = 0;
    while (n > 0) {
        while (ch->out_idx < ch->nout && ch->out_off >= ch->out[ch->out_idx].len) {
            ch->out_idx++;
            ch->out_off = 0;
        }
        if (ch->out_idx >= ch->nout)
            break;
        u32 avail = ch->out[ch->out_idx].len - ch->out_off;
        u32 take = n < avail ? n : avail;
        if (!wrma(ch->out[ch->out_idx].addr + ch->out_off, p, take))
            break;
        ch->out_off += take;
        p += take;
        n -= take;
        written += take;
    }
    return written;
}

static int chain_load_table(Chain *ch, u64 tbl_addr, u32 tbl_count, u16 start, int allow_indirect) {
    u16 idx = start;
    for (u32 steps = 0; steps < tbl_count && steps < MAX_DESCS; steps++) {
        if (idx >= tbl_count)
            return 0;
        u8 d[16];
        if (!rdma(tbl_addr + (u64)idx * 16, d, 16))
            return 0;
        u64 addr = get64(d);
        u32 len = get32(d + 8);
        u16 flags = get16(d + 12);
        u16 next = get16(d + 14);
        if (flags & VRING_DESC_F_INDIRECT) {
            if (!allow_indirect || (flags & VRING_DESC_F_NEXT) || !len || (len & 15) || len > MAX_DESCS * 16u || !gpa_ok(addr, len))
                return 0;
            if (!chain_load_table(ch, addr, len / 16, 0, 0))
                return 0;
        } else if (len) {
            if (!gpa_ok(addr, len))
                return 0;
            if (flags & VRING_DESC_F_WRITE) {
                if (ch->nout >= MAX_DESCS)
                    return 0;
                ch->out[ch->nout++] = (IoVec){addr, len};
                ch->out_total += len;
            } else {
                if (ch->nin >= MAX_DESCS)
                    return 0;
                ch->in[ch->nin++] = (IoVec){addr, len};
                ch->in_total += len;
            }
        }
        if (!(flags & VRING_DESC_F_NEXT))
            return 1;
        idx = next;
    }
    return 0;
}

/* ---- Response writer ---- */
typedef struct {
    u32 type, flags;
    u64 fence_id;
    u32 ctx_id;
    u8  ring_idx;
} CtrlHdr;

static void hdr_parse(const u8 b[24], CtrlHdr *h) {
    h->type     = get32(b + 0);
    h->flags    = get32(b + 4);
    h->fence_id = get64(b + 8);
    h->ctx_id   = get32(b + 16);
    h->ring_idx = b[20];
}
static void hdr_encode(u8 b[24], u32 resp_type, const CtrlHdr *req) {
    memset(b, 0, 24);
    put32(b + 0, resp_type);
    if (req && (req->flags & VIRTIO_GPU_FLAG_FENCE)) {
        put32(b + 4, VIRTIO_GPU_FLAG_FENCE);
        put64(b + 8, req->fence_id);
    }
    if (req)
        b[20] = req->ring_idx;
}
static u32 reply_nodata(Chain *ch, u32 resp_type, const CtrlHdr *req) {
    u8 r[24];
    hdr_encode(r, resp_type, req);
    return chain_write(ch, r, sizeof r);
}

/* ---- Scanout publishing ---- */
static void scanout_publish(Resource *res, u64 flush_ns) {
    if (!res || !scan_rw || !scan_rh)
        return;
    if ((u64)scan_rx + scan_rw > res->w || (u64)scan_ry + scan_rh > res->h)
        return;
    int w = (int)scan_rw, h = (int)scan_rh;
    size_t pitch = (size_t)w * 4;
    size_t need = pitch * (size_t)h;
    if (need > (size_t)MAX_DIM * MAX_DIM * 4)
        return;

    int bgrx = (res->format == FMT_B8G8R8X8_UNORM || res->format == FMT_B8G8R8A8_UNORM);
    int full = (scan_rx == 0 && scan_ry == 0 && scan_rw == res->w && scan_rh <= res->h);

    // Zero-copy path: full-width top-aligned BGRX/BGRA scanout backed by an mmap buffer.
    if (res->is_mmap && bgrx && full) {
        if (res->swapped_from >= 0 && scan_rh <= res->last_scan_h) {
            int slot = res->swapped_from;
            pthread_mutex_lock(&vgpu_mu);
            scan_front = slot;
            scan_w = w;
            scan_h = h;
            scan_pitch = (int)pitch;
            scan_seq++;
            scan_flush_ns = flush_ns;
            scan_active = 1;
            pthread_mutex_unlock(&vgpu_mu);
            return;
        }
        res_materialize(res);
        pthread_mutex_lock(&vgpu_mu);
        int slot = free_slot(scan_front, 0);
        pthread_mutex_unlock(&vgpu_mu);
        if (slot < 0)
            return;
        slot_detach_owner(slot);
        if (!scan_buf[slot]) {
            void *m = mmap(NULL, (size_t)MAX_DIM * MAX_DIM * 4, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
            if (m == MAP_FAILED)
                return;
            scan_buf[slot] = m;
        }
        u8 *tmp = scan_buf[slot];
        scan_buf[slot] = res->data;
        res->data = tmp;
        res->swapped_from = slot;
        res->last_scan_h = scan_rh;

        pthread_mutex_lock(&vgpu_mu);
        scan_front = slot;
        scan_w = w;
        scan_h = h;
        scan_pitch = (int)pitch;
        scan_seq++;
        scan_flush_ns = flush_ns;
        scan_active = 1;
        pthread_mutex_unlock(&vgpu_mu);
        return;
    }

    res_materialize(res);

    // A slot no reader can see: readers only take the front, and only this thread moves the front.
    pthread_mutex_lock(&vgpu_mu);
    int slot = free_slot(scan_front, 0);
    pthread_mutex_unlock(&vgpu_mu);
    if (slot < 0)
        return;
    slot_detach_owner(slot);
    if (!scan_buf[slot]) { // reserved once, never freed or moved
        void *m = mmap(NULL, (size_t)MAX_DIM * MAX_DIM * 4, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (m == MAP_FAILED)
            return;
        scan_buf[slot] = m;
    }

    u8 *dst = scan_buf[slot];
    if (bgrx) {
        for (int y = 0; y < h; y++) {
            const u8 *src = res->data + ((size_t)(scan_ry + (u32)y) * res->w + scan_rx) * 4;
            memcpy(dst + (size_t)y * pitch, src, pitch);
        }
    } else {
        for (int y = 0; y < h; y++) {
            const u8 *src = res->data + ((size_t)(scan_ry + (u32)y) * res->w + scan_rx) * 4;
            u8 *drow = dst + (size_t)y * pitch;
            for (int x = 0; x < w; x++)
                pixel_to_bgra(res->format, src + x * 4, drow + x * 4);
        }
    }

    pthread_mutex_lock(&vgpu_mu);
    scan_front = slot;
    scan_w = w;
    scan_h = h;
    scan_pitch = (int)pitch;
    scan_seq++;
    scan_flush_ns = flush_ns;
    scan_active = 1;
    pthread_mutex_unlock(&vgpu_mu);
}

/* ---- Control queue commands ---- */
static u32 cmd_get_display_info(Chain *ch, const CtrlHdr *req) {
    int w = 1280, h = 800;
    vgpu_display_size(&w, &h);
    u8 resp[24 + VIRTIO_GPU_MAX_SCANOUTS * 24];
    memset(resp, 0, sizeof resp);
    hdr_encode(resp, RESP_OK_DISPLAY_INFO, req);
    put32(resp + 24 + 0, 0);          // r.x
    put32(resp + 24 + 4, 0);          // r.y
    put32(resp + 24 + 8, (u32)w);     // r.width
    put32(resp + 24 + 12, (u32)h);    // r.height
    put32(resp + 24 + 16, 1);         // enabled
    put32(resp + 24 + 20, 0);         // flags
    return chain_write(ch, resp, sizeof resp);
}
static u32 cmd_get_edid(Chain *ch, const CtrlHdr *req) {
    u8 arg[8];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 scanout = get32(arg);
    if (scanout != 0)
        return reply_nodata(ch, RESP_ERR_INVALID_SCANOUT_ID, req);
    u8 resp[24 + 8 + 1024];
    memset(resp, 0, sizeof resp);
    u8 edid[128];
    if (!vgpu_edid(edid))
        return reply_nodata(ch, RESP_ERR_UNSPEC, req);
    hdr_encode(resp, RESP_OK_EDID, req);
    put32(resp + 24, 128);
    memcpy(resp + 32, edid, 128);
    return chain_write(ch, resp, sizeof resp);
}
static u32 cmd_resource_create_2d(Chain *ch, const CtrlHdr *req) {
    u8 arg[16];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 id = get32(arg + 0), fmt = get32(arg + 4), w = get32(arg + 8), h = get32(arg + 12);
    if (!id || res_find(id))
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if (!fmt_supported(fmt) || !w || !h || w > MAX_DIM || h > MAX_DIM)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u64 bytes = (u64)w * h * 4;
    if (total_res_bytes + bytes > MAX_TOTAL_BYTES)
        return reply_nodata(ch, RESP_ERR_OUT_OF_MEMORY, req);
    Resource *slot = NULL;
    for (int i = 0; i < MAX_RESOURCES; i++)
        if (!resources[i].id) { slot = &resources[i]; break; }
    if (!slot)
        return reply_nodata(ch, RESP_ERR_OUT_OF_MEMORY, req);
    int use_mmap = 0;
    u8 *data = res_alloc_data(w, h, fmt, &use_mmap);
    if (!data)
        return reply_nodata(ch, RESP_ERR_OUT_OF_MEMORY, req);
    slot->id = id;
    slot->format = fmt;
    slot->w = w;
    slot->h = h;
    slot->gen = 0;
    slot->data = data;
    slot->is_mmap = use_mmap;
    slot->swapped_from = -1;
    total_res_bytes += bytes;
    LOG("create_2d id=%u fmt=%u %ux%u\n", id, fmt, w, h);
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_resource_unref(Chain *ch, const CtrlHdr *req) {
    u8 arg[8];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 id = get32(arg);
    Resource *r = res_find(id);
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if (scan_res_id == id) {
        scan_res_id = 0;
        pthread_mutex_lock(&vgpu_mu);
        scan_active = 0;
        pthread_mutex_unlock(&vgpu_mu);
    }
    if (cur_res_id == id) {
        cur_res_id = 0;
        pthread_mutex_lock(&vgpu_mu);
        cur_on = 0;
        pthread_mutex_unlock(&vgpu_mu);
    }
    res_free(r);
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_resource_attach_backing(Chain *ch, const CtrlHdr *req) {
    u8 arg[8];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 id = get32(arg + 0), nr = get32(arg + 4);
    Resource *r = res_find(id);
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if (!nr || nr > MAX_BACKING)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    BackingEntry *entries = calloc(nr, sizeof *entries); // zeroed padding: the list goes into suspend files
    if (!entries)
        return reply_nodata(ch, RESP_ERR_OUT_OF_MEMORY, req);
    u64 total = 0;
    for (u32 i = 0; i < nr; i++) {
        u8 e[16];
        if (!chain_read(ch, e, sizeof e)) {
            free(entries);
            return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
        }
        u64 addr = get64(e + 0);
        u32 len = get32(e + 8);
        if (!len || !gpa_ok(addr, len) || total > ~0ull - len) {
            free(entries);
            return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
        }
        entries[i] = (BackingEntry){addr, len};
        total += len;
    }
    res_detach(r);
    r->backing = entries;
    r->nr_backing = nr;
    r->backing_bytes = total;
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_resource_detach_backing(Chain *ch, const CtrlHdr *req) {
    u8 arg[8];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    Resource *r = res_find(get32(arg));
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    res_detach(r);
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_set_scanout(Chain *ch, const CtrlHdr *req) {
    u8 arg[24];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 x = get32(arg + 0), y = get32(arg + 4), w = get32(arg + 8), h = get32(arg + 12);
    u32 scanout_id = get32(arg + 16), res_id = get32(arg + 20);
    if (scanout_id != 0)
        return reply_nodata(ch, RESP_ERR_INVALID_SCANOUT_ID, req);
    if (!res_id) {
        scan_res_id = scan_rx = scan_ry = scan_rw = scan_rh = 0;
        pthread_mutex_lock(&vgpu_mu);
        scan_active = 0;
        pthread_mutex_unlock(&vgpu_mu);
        return reply_nodata(ch, RESP_OK_NODATA, req);
    }
    Resource *r = res_find(res_id);
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if (!w || !h || (u64)x + w > r->w || (u64)y + h > r->h)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    scan_res_id = res_id;
    scan_rx = x; scan_ry = y; scan_rw = w; scan_rh = h;
    LOG("set_scanout id=%u rect=%u,%u %ux%u\n", res_id, x, y, w, h);
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_transfer_to_host_2d(Chain *ch, const CtrlHdr *req) {
    u8 arg[32];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 x = get32(arg + 0), y = get32(arg + 4), w = get32(arg + 8), h = get32(arg + 12);
    u64 offset = get64(arg + 16);
    u32 res_id = get32(arg + 24);
    Resource *r = res_find(res_id);
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if ((u64)x + w > r->w || (u64)y + h > r->h)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    if (!w || !h)
        return reply_nodata(ch, RESP_OK_NODATA, req);
    if (!r->backing)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u64 stride = (u64)r->w * 4;
    u64 row_bytes = (u64)w * 4;
    // Validate the entire range before copying.
    u64 last_off = offset + (u64)(h - 1) * stride;
    if (last_off < offset || last_off > r->backing_bytes || row_bytes > r->backing_bytes - last_off)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    int full_vis = (x == 0 && y == 0 && w == r->w && (h == r->h || (r->last_scan_h && h >= r->last_scan_h)));
    if (!full_vis)
        res_materialize(r);
    BackingCursor bc = {0};
    u64 t0 = vs_now();
    if (w == r->w) {
        u8 *dst = r->data + (u64)y * stride;
        if (!backing_read(r, &bc, offset, dst, (u64)h * stride))
            return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    } else {
        for (u32 row = 0; row < h; row++) {
            u64 src_off = offset + (u64)row * stride;
            u8 *dst = r->data + ((u64)(y + row) * r->w + x) * 4;
            if (!backing_read(r, &bc, src_off, dst, row_bytes))
                return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
        }
    }
    if (full_vis && r->swapped_from >= 0) {
        if (h < r->h && r->swapped_from < NSLOTS && scan_buf[r->swapped_from]) {
            // Preserve padding rows h..r->h-1 so stale pixels from the swapped slot never leak.
            size_t tail_off = (size_t)h * stride;
            size_t tail_bytes = (size_t)(r->h - h) * stride;
            memcpy(r->data + tail_off, scan_buf[r->swapped_from] + tail_off, tail_bytes);
        }
        r->swapped_from = -1;
    }
    r->gen++;
    vs.transfers++, vs.tbytes += row_bytes * h, vs.tns += vs_now() - t0;
    vs_tick();
    return reply_nodata(ch, RESP_OK_NODATA, req);
}
static u32 cmd_resource_flush(Chain *ch, const CtrlHdr *req) {
    u8 arg[24];
    if (!chain_read(ch, arg, sizeof arg))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    u32 x = get32(arg + 0), y = get32(arg + 4), w = get32(arg + 8), h = get32(arg + 12);
    u32 res_id = get32(arg + 16);
    Resource *r = res_find(res_id);
    if (!r)
        return reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, req);
    if ((u64)x + w > r->w || (u64)y + h > r->h)
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, req);
    vs.flushes++;
    if (res_id == scan_res_id) {
        u64 t0 = vs_now();
        if (t0 && vs.last_flush) {
            u64 gap = t0 - vs.last_flush;
            if (gap < 2000000000ull) {
                vs.fgap_sum += gap, vs.fgap_n++;
                if (gap > vs.fgap_max) vs.fgap_max = gap;
            }
        }
        if (t0) vs.last_flush = t0;
        scanout_publish(r, t0);
        vs.publishes++, vs.pns += vs_now() - t0;
    }
    vs_tick();
    return reply_nodata(ch, RESP_OK_NODATA, req);
}

static u32 handle_control(Chain *ch) {
    u8 hbuf[24];
    if (!chain_read(ch, hbuf, sizeof hbuf))
        return reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, NULL);
    CtrlHdr req;
    hdr_parse(hbuf, &req);
    switch (req.type) {
    case CMD_GET_DISPLAY_INFO:        return cmd_get_display_info(ch, &req);
    case CMD_GET_EDID:                return cmd_get_edid(ch, &req);
    case CMD_RESOURCE_CREATE_2D:      return cmd_resource_create_2d(ch, &req);
    case CMD_RESOURCE_UNREF:          return cmd_resource_unref(ch, &req);
    case CMD_RESOURCE_ATTACH_BACKING: return cmd_resource_attach_backing(ch, &req);
    case CMD_RESOURCE_DETACH_BACKING: return cmd_resource_detach_backing(ch, &req);
    case CMD_SET_SCANOUT:             return cmd_set_scanout(ch, &req);
    case CMD_TRANSFER_TO_HOST_2D:     return cmd_transfer_to_host_2d(ch, &req);
    case CMD_RESOURCE_FLUSH:          return cmd_resource_flush(ch, &req);
    default:
        LOG("unknown control cmd 0x%x\n", req.type);
        return reply_nodata(ch, RESP_ERR_UNSPEC, &req);
    }
}

/* ---- Cursor queue commands ---- */
static u32 handle_cursor(Chain *ch) {
    u8 buf[56];
    if (!chain_read(ch, buf, sizeof buf))
        return ch->nout ? reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, NULL) : 0;
    CtrlHdr req;
    hdr_parse(buf, &req);
    u32 scanout_id = get32(buf + 24);
    int32_t x = (int32_t)get32(buf + 28);
    int32_t y = (int32_t)get32(buf + 32);
    u32 res_id = get32(buf + 40);
    u32 hot_x = get32(buf + 44);
    u32 hot_y = get32(buf + 48);

    if (scanout_id != 0)
        return ch->nout ? reply_nodata(ch, RESP_ERR_INVALID_SCANOUT_ID, &req) : 0;

    if (req.type == CMD_MOVE_CURSOR) {
        pthread_mutex_lock(&vgpu_mu);
        cur_x = x;
        cur_y = y;
        pthread_mutex_unlock(&vgpu_mu);
        return ch->nout ? reply_nodata(ch, RESP_OK_NODATA, &req) : 0;
    }
    if (req.type != CMD_UPDATE_CURSOR)
        return ch->nout ? reply_nodata(ch, RESP_ERR_UNSPEC, &req) : 0;

    if (!res_id) {
        cur_res_id = 0;
        pthread_mutex_lock(&vgpu_mu);
        cur_on = 0;
        cur_x = x;
        cur_y = y;
        pthread_mutex_unlock(&vgpu_mu);
        return ch->nout ? reply_nodata(ch, RESP_OK_NODATA, &req) : 0;
    }
    Resource *r = res_find(res_id);
    if (!r)
        return ch->nout ? reply_nodata(ch, RESP_ERR_INVALID_RESOURCE_ID, &req) : 0;
    if (!r->w || !r->h || r->w > MAX_CURSOR_DIM || r->h > MAX_CURSOR_DIM)
        return ch->nout ? reply_nodata(ch, RESP_ERR_INVALID_PARAMETER, &req) : 0;

    int hx = hot_x < r->w ? (int)hot_x : (int)r->w - 1;
    int hy = hot_y < r->h ? (int)hot_y : (int)r->h - 1;
    int changed = (res_id != cur_res_id || r->gen != cur_res_gen || hx != cur_hot_x || hy != cur_hot_y);

    if (changed) {
        pthread_mutex_lock(&vgpu_mu);
        int slot = free_slot(cur_slot, 1);
        pthread_mutex_unlock(&vgpu_mu);
        if (slot < 0) // cannot happen (see free_slot)
            return ch->nout ? reply_nodata(ch, RESP_ERR_UNSPEC, &req) : 0;

        res_materialize(r);
        cursor_convert(r, cur_buf[slot]);

        pthread_mutex_lock(&vgpu_mu);
        cur_slot = slot;
        cur_w = (int)r->w;
        cur_h = (int)r->h;
        cur_hot_x = hx;
        cur_hot_y = hy;
        cur_x = x;
        cur_y = y;
        cur_on = 1;
        cur_serial++;
        pthread_mutex_unlock(&vgpu_mu);

        cur_res_id = res_id;
        cur_res_gen = r->gen;
    } else {
        pthread_mutex_lock(&vgpu_mu);
        cur_x = x;
        cur_y = y;
        cur_on = 1;
        pthread_mutex_unlock(&vgpu_mu);
    }
    return ch->nout ? reply_nodata(ch, RESP_OK_NODATA, &req) : 0;
}

/* ---- Virtqueue processing ---- */
static void vq_process(int qi) {
    Virtq *q = &vq[qi];
    if (!(dev_status & STATUS_DRIVER_OK) || !q->enable || !q->size)
        return;
    if (!gpa_ok(q->desc, (u64)q->size * 16) ||
        !gpa_ok(q->avail, 6 + (u64)q->size * 2) ||
        !gpa_ok(q->used, 6 + (u64)q->size * 8))
        return;

    u16 avail_idx = 0, avail_flags = 0;
    if (!rdma(q->avail, &avail_flags, 2) || !rdma(q->avail + 2, &avail_idx, 2))
        return;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);

    int did = 0;
    u16 pending = (u16)(avail_idx - q->last_avail);
    if (pending > q->size)
        pending = q->size;
    for (u16 k = 0; k < pending; k++) {
        u16 head = 0;
        u16 slot = q->last_avail % q->size;
        if (!rdma(q->avail + 4 + (u64)slot * 2, &head, 2))
            break;
        q->last_avail++;
        Chain ch;
        memset(&ch, 0, sizeof ch);
        u32 written = 0;
        if (chain_load_table(&ch, q->desc, q->size, head, 1))
            written = qi == QUEUE_CONTROL ? handle_control(&ch) : handle_cursor(&ch);
        else
            LOG("bad descriptor chain on queue %d head %u\n", qi, head);

        u8 elem[8];
        put32(elem + 0, head);
        put32(elem + 4, written);
        u16 uslot = q->used_idx % q->size;
        wrma(q->used + 4 + (u64)uslot * 8, elem, 8);
        q->used_idx++;
        did = 1;
    }
    if (did) {
        __atomic_thread_fence(__ATOMIC_RELEASE);
        wrma(q->used + 2, &q->used_idx, 2);
        // The flag is only a hint. Haiku sets it while its interrupt handler runs, after waking the thread that sends the
        // next command, and needs one interrupt per command: a command answered in that window would never wake it, and
        // its display stops for good. An extra MSI is harmless. INTx honors the flag: the firmware polls with it set, and
        // would leave a shared line asserted.
        if (!(avail_flags & VRING_AVAIL_F_NO_INTERRUPT) || (vgpu_msix_state() & 1))
            raise_irq(ISR_QUEUE, q->msix_vec);
    }
}

/* ---- Common config / device config / MSI-X MMIO ---- */
static u64 common_rd(u32 r, int n) {
    u8 buf[LEN_COMMON];
    memset(buf, 0, sizeof buf);
    Virtq *q = queue_sel < NQUEUES ? &vq[queue_sel] : NULL;
    put32(buf + 0x00, dev_feat_sel);
    u32 df = dev_feat_sel == 0 ? (u32)OFFERED_FEATURES : dev_feat_sel == 1 ? (u32)(OFFERED_FEATURES >> 32) : 0;
    put32(buf + 0x04, df);
    put32(buf + 0x08, drv_feat_sel);
    u32 rf = drv_feat_sel == 0 ? (u32)drv_feat : drv_feat_sel == 1 ? (u32)(drv_feat >> 32) : 0;
    put32(buf + 0x0c, rf);
    put16(buf + 0x10, cfg_msix_vec);
    put16(buf + 0x12, NQUEUES);
    buf[0x14] = dev_status;
    buf[0x15] = cfg_gen;
    put16(buf + 0x16, queue_sel);
    if (q) {
        put16(buf + 0x18, q->size);
        put16(buf + 0x1a, q->msix_vec);
        put16(buf + 0x1c, q->enable);
        put16(buf + 0x1e, queue_sel); // queue_notify_off
        put64(buf + 0x20, q->desc);
        put64(buf + 0x28, q->avail);
        put64(buf + 0x30, q->used);
    }
    u64 v = 0;
    if (r < LEN_COMMON)
        memcpy(&v, buf + r, (u32)n <= LEN_COMMON - r ? (u32)n : LEN_COMMON - r);
    return v;
}
static void vgpu_virtio_reset(void);
static void set_status(u8 st) {
    if (!st) {
        vgpu_virtio_reset();
        return;
    }
    if ((st & STATUS_FEATURES_OK) && !(dev_status & STATUS_FEATURES_OK)) {
        if ((drv_feat & VIRTIO_F_VERSION_1) == 0 || (drv_feat & ~OFFERED_FEATURES) != 0)
            st &= ~STATUS_FEATURES_OK;
    }
    dev_status = st;
    atomic_store_explicit(&driver_ok, (st & STATUS_DRIVER_OK) != 0, memory_order_release);
}
static int is_pow2(u16 x) { return x && !(x & (x - 1)); }
static void common_wr(u32 r, int n, u64 v) {
    Virtq *q = queue_sel < NQUEUES ? &vq[queue_sel] : NULL;
    // Handle exact natural writes directly; handle 32-bit halves of 64-bit ring addresses.
    switch (r) {
    case 0x00: dev_feat_sel = (u32)v; return;
    case 0x08: drv_feat_sel = (u32)v; return;
    case 0x0c:
        if (drv_feat_sel == 0)
            drv_feat = (drv_feat & ~0xffffffffull) | ((u32)v);
        else if (drv_feat_sel == 1)
            drv_feat = (drv_feat & 0xffffffffull) | ((u64)(u32)v << 32);
        return;
    case 0x10: cfg_msix_vec = (u16)v < MSIX_VECS ? (u16)v : MSIX_NO_VECTOR; return;
    case 0x14: set_status((u8)v); return;
    case 0x16: queue_sel = (u16)v; return;
    case 0x18:
        if (q && !q->enable && is_pow2((u16)v) && (u16)v <= QUEUE_MAX_SIZE)
            q->size = (u16)v;
        return;
    case 0x1a: if (q) q->msix_vec = (u16)v < MSIX_VECS ? (u16)v : MSIX_NO_VECTOR; return;
    case 0x1c:
        if (q) {
            int on = (v & 1) != 0;
            if (on && !q->enable) {
                q->last_avail = 0;
                q->used_idx = 0;
            }
            q->enable = (u16)on;
        }
        return;
    case 0x20:
        if (q) q->desc = n == 8 ? v : (q->desc & ~0xffffffffull) | (u32)v;
        return;
    case 0x24:
        if (q) q->desc = (q->desc & 0xffffffffull) | ((u64)(u32)v << 32);
        return;
    case 0x28:
        if (q) q->avail = n == 8 ? v : (q->avail & ~0xffffffffull) | (u32)v;
        return;
    case 0x2c:
        if (q) q->avail = (q->avail & 0xffffffffull) | ((u64)(u32)v << 32);
        return;
    case 0x30:
        if (q) q->used = n == 8 ? v : (q->used & ~0xffffffffull) | (u32)v;
        return;
    case 0x34:
        if (q) q->used = (q->used & 0xffffffffull) | ((u64)(u32)v << 32);
        return;
    default:
        return;
    }
}

static u64 device_rd(u32 r, int n) {
    u8 buf[LEN_DEVICE];
    memset(buf, 0, sizeof buf);
    put32(buf + 0, events_read);
    put32(buf + 4, 0);
    put32(buf + 8, 1); // num_scanouts
    put32(buf + 12, 0); // num_capsets
    u64 v = 0;
    if (r < LEN_DEVICE)
        memcpy(&v, buf + r, (u32)n <= LEN_DEVICE - r ? (u32)n : LEN_DEVICE - r);
    return v;
}
static void device_wr(u32 r, int n, u64 v) {
    (void)n;
    if (r == 4) {
        u32 clr = (u32)v;
        if (events_read & clr) {
            events_read &= ~clr;
            cfg_gen++;
        }
    }
}

static void msix_mmio(u32 r, void *b, int n, int wr) {
    if (r >= OFF_MSIX_P && r < OFF_MSIX_P + LEN_MSIX_P) {
        if (!wr) {
            u64 v = msix_pba >> ((r - OFF_MSIX_P) * 8);
            memcpy(b, &v, (u32)n <= 8 ? (u32)n : 8);
        }
        return;
    }
    if (r < OFF_MSIX_T || r >= OFF_MSIX_T + LEN_MSIX_T || (n != 4 && n != 8) || (r & (n - 1)))
        return;
    u32 rel = r - OFF_MSIX_T;
    int i = rel / 16, f = rel & 15;
    if (n == 8) {
        if (!wr) {
            u64 v = f == 0 ? msix[i].addr : (u64)msix[i].data | ((u64)msix[i].ctrl << 32);
            memcpy(b, &v, 8);
        } else {
            u64 v;
            memcpy(&v, b, 8);
            if (f == 0) {
                msix[i].addr = v & ~3ull;
            } else {
                msix[i].data = (u32)v;
                u32 old = msix[i].ctrl;
                msix[i].ctrl = (u32)(v >> 32) & 1;
                if ((old & 1) && !(msix[i].ctrl & 1) && (msix_pba & (1ull << i)))
                    msix_fire((u16)i);
            }
        }
        return;
    }
    if (!wr) {
        u32 v = f == 0 ? (u32)msix[i].addr : f == 4 ? (u32)(msix[i].addr >> 32) : f == 8 ? msix[i].data : msix[i].ctrl;
        memcpy(b, &v, 4);
        return;
    }
    u32 v;
    memcpy(&v, b, 4);
    if (f == 0) msix[i].addr = (msix[i].addr & ~0xffffffffull) | (v & ~3u);
    else if (f == 4) msix[i].addr = (msix[i].addr & 0xffffffffull) | ((u64)v << 32);
    else if (f == 8) msix[i].data = v;
    else {
        u32 old = msix[i].ctrl;
        msix[i].ctrl = v & 1;
        if ((old & 1) && !(msix[i].ctrl & 1) && (msix_pba & (1ull << i)))
            msix_fire((u16)i);
    }
}

static void vgpu_virtio_reset(void) {
    res_free_all();
    dev_feat_sel = drv_feat_sel = 0;
    drv_feat = 0;
    cfg_msix_vec = MSIX_NO_VECTOR;
    queue_sel = 0;
    dev_status = 0;
    cfg_gen = 0;
    isr = 0;
    atomic_store_explicit(&driver_ok, 0, memory_order_release);
    events_read = 0;
    atomic_store_explicit(&display_event_due, 0, memory_order_release);
    for (int i = 0; i < NQUEUES; i++)
        vq[i] = (Virtq){.size = QUEUE_MAX_SIZE, .msix_vec = MSIX_NO_VECTOR};
    scan_res_id = scan_rx = scan_ry = scan_rw = scan_rh = 0;
    cur_res_id = 0;
    cur_res_gen = 0;
    pthread_mutex_lock(&vgpu_mu);
    scan_active = 0;
    cur_on = 0;
    pthread_mutex_unlock(&vgpu_mu);
    vgpu_irq(0);
}

/* ---- Public API ---- */
void vgpu_reset(CPU *c) {
    if (c)
        cpu = c;
    log_ = getenv("VGPU_LOG") ? atoi(getenv("VGPU_LOG")) : 0;
    vgpu_virtio_reset();
    for (int i = 0; i < MSIX_VECS; i++)
        msix[i] = (MsixEntry){.ctrl = 1}; // masked on reset per PCIe spec
    msix_pba = 0;
}

void vgpu_mmio(u32 off, void *b, int n, int wr) {
    if (n <= 0 || n > 8 || off >= VGPU_BAR_SIZE)
        return;
    if (off >= OFF_MSIX_T && off < OFF_MSIX_P + LEN_MSIX_P) {
        msix_mmio(off, b, n, wr);
        return;
    }
    if (off >= OFF_COMMON && off < OFF_COMMON + LEN_COMMON) {
        u32 r = off - OFF_COMMON;
        if (!wr) {
            u64 v = common_rd(r, n);
            memcpy(b, &v, n);
        } else {
            u64 v = 0;
            memcpy(&v, b, n);
            common_wr(r, n, v);
        }
        return;
    }
    if (off >= OFF_ISR && off < OFF_ISR + LEN_ISR) {
        if (!wr) {
            u8 val = isr;
            isr = 0;
            if (!(vgpu_msix_state() & 1))
                vgpu_irq(0);
            memset(b, 0, n);
            *(u8 *)b = val;
        }
        return;
    }
    if (off >= OFF_DEVICE && off < OFF_DEVICE + LEN_DEVICE) {
        u32 r = off - OFF_DEVICE;
        if (!wr) {
            u64 v = device_rd(r, n);
            memcpy(b, &v, n);
        } else {
            u64 v = 0;
            memcpy(&v, b, n);
            device_wr(r, n, v);
        }
        return;
    }
    if (off >= OFF_NOTIFY && off < OFF_NOTIFY + LEN_NOTIFY) {
        if (wr) {
            u32 qi = (off - OFF_NOTIFY) / 4;
            if (qi < NQUEUES)
                vq_process((int)qi);
        } else {
            memset(b, 0, n);
        }
        return;
    }
    if (!wr)
        memset(b, 0, n);
}

void vgpu_notify_display(void) {
    atomic_store_explicit(&display_event_due, 1, memory_order_release);
}

void vgpu_poll(void) {
    if (atomic_exchange_explicit(&display_event_due, 0, memory_order_acq_rel)) {
        if (atomic_load_explicit(&driver_ok, memory_order_acquire)) {
            events_read |= VIRTIO_GPU_EVENT_DISPLAY;
            cfg_gen++;
            raise_irq(ISR_CONFIG, cfg_msix_vec);
        }
    }
}

int vgpu_follows(void) {
    return atomic_load_explicit(&driver_ok, memory_order_acquire);
}

int vgpu_screen(Screen *s) {
    pthread_mutex_lock(&vgpu_mu);
    int r = reader_index();
    int ok = r >= 0 && scan_active && scan_front >= 0 && scan_buf[scan_front] && scan_w > 0 && scan_h > 0;
    if (r >= 0)
        readers[r].scan = ok ? scan_front : -1; // pinned until this thread asks again
    if (ok) {
        s->p = scan_buf[scan_front];
        s->w = scan_w;
        s->h = scan_h;
        s->pitch = scan_pitch;
        s->seq = scan_seq;
        s->flush_ns = scan_flush_ns;
    }
    pthread_mutex_unlock(&vgpu_mu);
    return ok;
}

int vgpu_pointer(Pointer *p, int *hot_x, int *hot_y) {
    pthread_mutex_lock(&vgpu_mu);
    int r = p ? reader_index() : -1;
    int ok = cur_on && cur_slot >= 0 && cur_w > 0 && cur_h > 0 && (!p || r >= 0);
    if (r >= 0)
        readers[r].cur = ok ? cur_slot : -1; // pinned until this thread asks again
    if (ok) {
        if (p) {
            p->x = cur_x;
            p->y = cur_y;
            p->w = cur_w;
            p->h = cur_h;
            p->serial = cur_serial;
            p->p = cur_buf[cur_slot];
            p->premult = 1;
            p->hx = cur_hot_x;
            p->hy = cur_hot_y;
        }
        if (hot_x) *hot_x = cur_hot_x;
        if (hot_y) *hot_y = cur_hot_y;
    }
    pthread_mutex_unlock(&vgpu_mu);
    return ok;
}

/* ---- Suspend and resume ----
   Saved: the virtio transport (features, status, queues, MSI-X), every resource with its pixels and its backing list,
   the scanout rectangle and the cursor. Load starts from a virtio reset and takes each value back only when it is
   one a guest could have set, the same checks the commands make, so a damaged or hostile file cannot reach past a
   limit. The pictures the window shows are rebuilt from the restored resources. */
typedef struct {
    u32 dev_feat_sel, drv_feat_sel;
    u64 drv_feat;
    u16 cfg_msix_vec, queue_sel;
    u8 dev_status, cfg_gen, isr, pad;
    u32 events_read;
    Virtq vq[NQUEUES];
    MsixEntry msix[MSIX_VECS];
    u64 msix_pba;
    u32 scan_res_id, scan_rx, scan_ry, scan_rw, scan_rh;
    u32 cur_res_id, cur_on, nres;
    int32_t cur_x, cur_y, cur_hot_x, cur_hot_y;
} VgpuState;
typedef struct {
    u32 id, format, w, h, nr_backing, pad;
    u64 gen;
} ResSave;

void vgpu_save(Snap *s) {
    VgpuState st;
    memset(&st, 0, sizeof st);
    st.dev_feat_sel = dev_feat_sel, st.drv_feat_sel = drv_feat_sel, st.drv_feat = drv_feat;
    st.cfg_msix_vec = cfg_msix_vec, st.queue_sel = queue_sel;
    st.dev_status = dev_status, st.cfg_gen = cfg_gen, st.isr = isr, st.events_read = events_read;
    memcpy(st.vq, vq, sizeof vq);
    memcpy(st.msix, msix, sizeof msix);
    st.msix_pba = msix_pba;
    st.scan_res_id = scan_res_id, st.scan_rx = scan_rx, st.scan_ry = scan_ry, st.scan_rw = scan_rw, st.scan_rh = scan_rh;
    st.cur_res_id = cur_res_id;
    pthread_mutex_lock(&vgpu_mu);
    st.cur_on = (u32)cur_on, st.cur_x = cur_x, st.cur_y = cur_y, st.cur_hot_x = cur_hot_x, st.cur_hot_y = cur_hot_y;
    pthread_mutex_unlock(&vgpu_mu);
    ResSave list[MAX_RESOURCES];
    u32 n = 0;
    for (int i = 0; i < MAX_RESOURCES; i++) {
        Resource *r = &resources[i];
        if (!r->id)
            continue;
        res_materialize(r);
        list[n] = (ResSave){r->id, r->format, r->w, r->h, r->backing ? r->nr_backing : 0, 0, r->gen};
        char tag[48];
        snprintf(tag, sizeof tag, "vgpu.res.%u.data", r->id);
        snap_put(s, tag, r->data, (size_t)r->w * r->h * 4);
        if (r->backing && r->nr_backing) {
            snprintf(tag, sizeof tag, "vgpu.res.%u.backing", r->id);
            snap_put(s, tag, r->backing, (size_t)r->nr_backing * sizeof *r->backing);
        }
        n++;
    }
    st.nres = n;
    SNAP_PUT(s, "vgpu", st);
    snap_put(s, "vgpu.res", list, (size_t)n * sizeof *list);
}

void vgpu_load(Snap *s) {
    VgpuState st;
    if (!SNAP_GET(s, "vgpu", st))
        return; // no record: the device stays as reset left it, and the guest driver sees a fresh device
    vgpu_virtio_reset();
    dev_feat_sel = st.dev_feat_sel, drv_feat_sel = st.drv_feat_sel;
    drv_feat = st.drv_feat & OFFERED_FEATURES;
    cfg_msix_vec = st.cfg_msix_vec < MSIX_VECS ? st.cfg_msix_vec : MSIX_NO_VECTOR;
    queue_sel = st.queue_sel;
    dev_status = st.dev_status;
    if ((dev_status & STATUS_FEATURES_OK) && !(drv_feat & VIRTIO_F_VERSION_1))
        dev_status &= (u8)~STATUS_FEATURES_OK;
    atomic_store_explicit(&driver_ok, (dev_status & STATUS_DRIVER_OK) != 0, memory_order_release);
    cfg_gen = st.cfg_gen, isr = st.isr & (ISR_QUEUE | ISR_CONFIG), events_read = st.events_read & VIRTIO_GPU_EVENT_DISPLAY;
    for (int i = 0; i < NQUEUES; i++) {
        Virtq q = st.vq[i];
        if (!is_pow2(q.size) || q.size > QUEUE_MAX_SIZE)
            q.size = QUEUE_MAX_SIZE, q.enable = 0;
        q.enable = !!q.enable;
        if (q.msix_vec >= MSIX_VECS)
            q.msix_vec = MSIX_NO_VECTOR;
        vq[i] = q;
    }
    for (int i = 0; i < MSIX_VECS; i++)
        msix[i] = (MsixEntry){st.msix[i].addr & ~3ull, st.msix[i].data, st.msix[i].ctrl & 1};
    msix_pba = st.msix_pba & ((1ull << MSIX_VECS) - 1);

    size_t bytes = snap_size(s, "vgpu.res");
    u32 n = st.nres <= MAX_RESOURCES && bytes == (size_t)st.nres * sizeof(ResSave) ? st.nres : 0;
    ResSave list[MAX_RESOURCES];
    if (n && !snap_get(s, "vgpu.res", list, bytes))
        n = 0;
    for (u32 k = 0; k < n; k++) {
        ResSave *rs = &list[k];
        u64 size = (u64)rs->w * rs->h * 4;
        if (!rs->id || res_find(rs->id) || !fmt_supported(rs->format) || !rs->w || !rs->h || rs->w > MAX_DIM ||
            rs->h > MAX_DIM || total_res_bytes + size > MAX_TOTAL_BYTES || rs->nr_backing > MAX_BACKING)
            continue; // as the create command would refuse it
        Resource *r = NULL;
        for (int i = 0; i < MAX_RESOURCES && !r; i++)
            if (!resources[i].id)
                r = &resources[i];
        int is_mmap = 0;
        u8 *data = r ? res_alloc_data(rs->w, rs->h, rs->format, &is_mmap) : NULL;
        if (!data)
            continue;
        char tag[48];
        snprintf(tag, sizeof tag, "vgpu.res.%u.data", rs->id);
        snap_get(s, tag, data, (size_t)size); // missing or resized: black, as a fresh resource
        *r = (Resource){.id = rs->id, .format = rs->format, .w = rs->w, .h = rs->h, .gen = rs->gen, .data = data, .is_mmap = is_mmap, .swapped_from = -1};
        total_res_bytes += size;
        if (rs->nr_backing) {
            BackingEntry *b = calloc(rs->nr_backing, sizeof *b);
            snprintf(tag, sizeof tag, "vgpu.res.%u.backing", rs->id);
            int ok = b && snap_get(s, tag, b, (size_t)rs->nr_backing * sizeof *b);
            u64 total = 0;
            for (u32 i = 0; ok && i < rs->nr_backing; i++) {
                if (!b[i].len || !gpa_ok(b[i].addr, b[i].len))
                    ok = 0; // as attach would refuse it
                total += b[i].len;
            }
            if (ok) {
                r->backing = b, r->nr_backing = rs->nr_backing, r->backing_bytes = total;
            } else {
                free(b); // no backing: the guest's next transfer fails cleanly, as for an unattached resource
            }
        }
    }

    Resource *sr = res_find(st.scan_res_id);
    if (sr && st.scan_rw && st.scan_rh && (u64)st.scan_rx + st.scan_rw <= sr->w && (u64)st.scan_ry + st.scan_rh <= sr->h) {
        scan_res_id = st.scan_res_id, scan_rx = st.scan_rx, scan_ry = st.scan_ry, scan_rw = st.scan_rw, scan_rh = st.scan_rh;
        scanout_publish(sr, 0);
    }
    Resource *cr = res_find(st.cur_res_id);
    if (st.cur_on && cr && cr->w <= MAX_CURSOR_DIM && cr->h <= MAX_CURSOR_DIM) {
        pthread_mutex_lock(&vgpu_mu);
        int slot = free_slot(cur_slot, 1);
        pthread_mutex_unlock(&vgpu_mu);
        if (slot >= 0) {
            cursor_convert(cr, cur_buf[slot]);
            pthread_mutex_lock(&vgpu_mu);
            cur_slot = slot, cur_w = (int)cr->w, cur_h = (int)cr->h;
            cur_hot_x = st.cur_hot_x >= 0 && st.cur_hot_x < (int)cr->w ? st.cur_hot_x : 0;
            cur_hot_y = st.cur_hot_y >= 0 && st.cur_hot_y < (int)cr->h ? st.cur_hot_y : 0;
            cur_x = st.cur_x, cur_y = st.cur_y, cur_on = 1, cur_serial++;
            pthread_mutex_unlock(&vgpu_mu);
            cur_res_id = cr->id, cur_res_gen = cr->gen;
        }
    }
    if (vgpu_msix_state() & 1)
        isr = 0; // with MSI-X on, nothing reads it
    else if (isr)
        vgpu_irq(1); // a pending INTx survives, as the line was up when the machine froze
    vgpu_notify_display(); // the window may have a different size now: the guest asks again
}
