// SPDX-License-Identifier: GPL-3.0-only
// SF3D. Only the snapshot and expanded draws leave the device thread.
#include "gpu.h"
#include <unistd.h>
#include "pc.h"
#include "snap.h"
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

typedef struct { u32 off, n; } Array;
static const GpuState initial = {
    .view = {0, 0, GPU_W, GPU_H}, .clip = {0, 0, GPU_W, GPU_H},
    .m = {1, 0, 0, 1}, .tint = ~0u, .mask = 15
};
static float number(u32 x) { float v; memcpy(&v, &x, 4); return v; }
static int valid(float x) { return x >= -4096 && x <= 4096; }
static int vertex(GpuVertex v) {
    return valid(v.x) && valid(v.y) && v.z >= 0 && v.z <= 1 && valid(v.u) && valid(v.v);
}
static GpuVertex fetch(GpuFrame *f, Array a, u32 i) {
    GpuVertex v;
    _Static_assert(sizeof v == 24, "vertex layout");
    memcpy(&v, f->upload + a.off + i * 24, 24);
    return v;
}
static int emit(GpuFrame *f, GpuState *s, GpuVertex v) {
    float *m = s->m, x = v.x, y = v.y;
    v.x = m[0] * x + m[2] * y + m[4];
    v.y = m[1] * x + m[3] * y + m[5];
    if (!valid(v.x) || !valid(v.y))
        return 0;
    f->vert[f->nvert++] = v;
    return 1;
}
static int draw(GpuFrame *f, GpuState *s, Array vb, Array ib, u32 op, const u32 *a) {
    u32 n = op == 4 ? 3 : op >= 25 ? 6 : a[1];
    if ((op == 23 || op == 24) && (!vb.n || (op == 24 && !ib.n)))
        return 4;
    if (!n || n > 65536 - f->nvert)
        return 5;
    GpuDraw *d = f->draw + f->ndraw++;
    *d = (GpuDraw){*s, f->nvert, n};
    if (op != 23 && op != 24) {
        d->state.mode = 0;
        if (op != 26)
            d->state.tex = 0;
    }
    if (op == 4) {
        for (int i = 0; i < 3; i++, a += 3) {
            GpuVertex v = {number(a[0]), number(a[1]), 0, 0, 0, a[2]};
            if (!vertex(v) || !emit(f, s, v))
                return 5;
        }
    } else if (op >= 25) {
        if (!(number(a[0]) < number(a[2]) && number(a[3]) < number(a[1])))
            return 5;
        for (int i = 0; i < 6; i++) {
            int x = (int[]){0, 0, 2, 0, 2, 2}[i], y = (int[]){1, 3, 3, 1, 3, 1}[i];
            GpuVertex v = {number(a[x]), number(a[y]), number(a[4]), number(a[6+x]), number(a[6+y]), a[5]};
            if (!vertex(v) || !emit(f, s, v))
                return 5;
        }
    } else {
        if ((u64)a[0] + n > (op == 23 ? vb.n : ib.n) ||
            (s->mode == 0 ? n % 3 : s->mode == 1 ? n < 3 : n % 2))
            return 5;
        for (u32 i = 0; i < n; i++) {
            u32 j = a[0] + i;
            if (op == 24) {
                u16 index;
                memcpy(&index, f->upload + ib.off + j * 2, 2);
                j = index;
            }
            if (j >= vb.n || !emit(f, s, fetch(f, vb, j)))
                return 5;
        }
    }
    return 0;
}
int gpu_decode(GpuFrame *f, const u32 slots[][16], u32 n, u32 *bad) {
    static const u8 arity[] = {0, 1, 0, 0, 9, 4, 4, 6, 1, 1, 1, 1, 1, 2, 1, 3, 3, 4, 1, 1, 1, 1, 1, 2, 2, 6, 10, 0, 0, 0, 2};
    GpuState s = initial, stack[8];
    Array vb[17] = {0}, ib[17] = {0};
    int depth = 0, ended = 0;
    *bad = ~0u;
    if (!n || n > 256)
        return 2;
    f->nvert = f->ndraw = f->read = f->x = f->y = 0;
    memset(f->tex, 0, sizeof f->tex);
    for (u32 i = 0; i < n; i++) {
        u32 op = slots[i][0];
        const u32 *a = slots[i] + 1;
        u32 x = a[0], y = a[1], w = a[2], h = a[3];
        *bad = i;
        if (!op || op > 30 || !(GPU_OPS & (1u << (op - 1))))
            return 3;
        for (int k = arity[op]; k < 15; k++)
            if (a[k])
                return 3;
        if (!i) {
            if (op != 1) return 4;
            f->clear = x;
            continue;
        }
        if (ended) {
            if (op == 3 && i == n - 1)
                return *bad = ~0u, 0;
            if (op != 30 || f->read) return 4;
            if (x >= GPU_W || y >= GPU_H) return 5;
            f->read = 1, f->x = x, f->y = y;
            continue;
        }
        switch (op) {
        case 2:
            if (depth) return 4;
            ended = 1;
            break;
        case 4: case 23: case 24: case 25: case 26: {
            int err = draw(f, &s, vb[s.vb], ib[s.ib], op, a);
            if (err) return err;
            break;
        }
        case 5: case 6:
            if (!w || !h || (u64)x + w > GPU_W || (u64)y + h > GPU_H) return 5;
            *(op == 5 ? &s.view : &s.clip) = (GpuRect){x, y, w, h};
            break;
        case 7:
            for (int k = 0; k < 6; k++)
                if (!valid(s.m[k] = number(a[k]))) return 5;
            break;
        case 8: s.tint = x; break;
        case 9: if (x > 2) return 5; s.blend = x; break;
        case 10: if (x > 2) return 5; s.cull = x; break;
        case 11: if (x > 1) return 5; s.front = x; break;
        case 12: if (x > 15) return 5; s.mask = x; break;
        case 13: if (x > 2 || y > 1) return 5; s.depth = x, s.write = y; break;
        case 14: if (x > 2) return 5; s.mode = x; break;
        case 15: case 16: {
            Array *t = op == 15 ? vb : ib;
            if (!x || x > 16) return 5;
            if (t[x].n) return 4;
            if (!w || y % (op == 15 ? 4 : 2) || y + (u64)w * (op == 15 ? 24 : 2) > 65536) return 5;
            t[x] = (Array){y, w};
            if (op == 15)
                for (u32 j = 0; j < w; j++)
                    if (!vertex(fetch(f, t[x], j))) return 5;
            break;
        }
        case 17:
            if (!x || x > 16) return 5;
            if (f->tex[x].w) return 4;
            if (!w || !h || y % 4 || y >= 65536 || (u64)w * h > (65536 - y) / 4) return 5;
            f->tex[x] = (GpuTexture){y, w, h};
            break;
        case 18: case 19: case 20:
            if (x > 16) return 5;
            if (x && !(op == 18 ? vb[x].n : op == 19 ? ib[x].n : f->tex[x].w)) return 4;
            *(op == 18 ? &s.vb : op == 19 ? &s.ib : &s.tex) = x;
            break;
        case 21: if (x > 1) return 5; s.filter = x; break;
        case 22: if (x > 1) return 5; s.address = x; break;
        case 27: if (depth == 8) return 4; stack[depth++] = s; break;
        case 28: if (!depth) return 4; s = stack[--depth]; break;
        case 29: s = initial; break;
        default: return 4;
        }
    }
    *bad = ~0u;
    return 4;
}

/* At most three generations can own storage, even if the GPU stops responding. */
typedef struct {
    GpuFrame frame;
    u64 generation;
    int used, ready;
    void *image;
    u32 pixel;
} Job;
static Job jobs[3];
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static u64 generation;
static struct {
    CPU *cpu;
    int pci;
    u64 base;
    u32 head, status, error, bad, pending, enable;
} g;
int gpu_pending(void) { return (g.pending & g.enable) != 0; }
static void irq(void) {
    if (g.pci)
        gpu_irq(gpu_pending());
}
void gpu_reset(CPU *c, int pci) {
    generation++;
    g = (typeof(g)){.cpu = c, .pci = pci};
    irq();
    metal_publish(NULL, 1);
}
static void fault(u32 code, u32 slot) {
    generation++;
    g.status = 3, g.error = code, g.bad = slot, g.pending |= 2;
    irq();
}
static int overlaps(u64 a, u64 n) {
    return n && (a > g.base ? a - g.base < GPU_BYTES : g.base - a < n);
}
static int region(void) {
    CPU *c = g.cpu;
    u64 a = g.base, high = 1ull << 32;
    if ((a & 4095) || a > ~0ull - GPU_BYTES)
        return 0;
    u64 off = a < high ? a : a - high, size = a < high ? c->ramsize : c->hi_size;
    if (off >= size || size - off < GPU_BYTES)
        return 0;
    if (overlaps(c->rom_pa, c->rom_size) || overlaps(c->fb_pa, c->fb_size))
        return 0;
    for (u32 i = 0; i < GPU_BYTES; i += 4096)
        if (!is_mem(c, a + i))
            return 0;
    return 1;
}
static void enable(int master) {
    u8 header[4096];
    if (!master || !region())
        return fault(1, ~0u);
    memcpy(header, g.cpu->ram + g.base, sizeof header);
    for (int i = 0; i < sizeof header; i++)
        if (header[i])
            return fault(1, ~0u);
    g.status = 1;
}
static void publish(u32 off, u32 v) {
    __atomic_thread_fence(__ATOMIC_RELEASE);
    ram_write(g.cpu, g.base + off, &v, 4);
}
static void kick(u32 prod, int master) {
    if (!g.status || g.status == 3)
        return;
    if (!master || !region())
        return fault(1, ~0u);
    u8 *p = g.cpu->ram + g.base;
    u32 n = prod - g.head;
    if (g.status != 1 || prod != __atomic_load_n((u32 *)p, __ATOMIC_ACQUIRE) || !n || n > 256)
        return fault(2, ~0u);
    g.status = 2;
    Job *j = NULL;
    for (int k = 0; k < 3; k++)
        if (!jobs[k].used) {
            j = jobs + k;
            break;
        }
    if (!j)
        return fault(6, ~0u);
    u32 slots[256][16], bad;
    for (u32 i = 0; i < n; i++)
        memcpy(slots[i], p + 0x1000 + ((g.head + i) & 255) * 64, 64);
    memcpy(j->frame.upload, p + 0x5000, 65536);
    int error = gpu_decode(&j->frame, slots, n, &bad);
    if (error)
        return fault(error, bad);
    j->used = 1, j->generation = generation;
    publish(0x80, g.head = prod);
    metal_submit(&j->frame);
}
void gpu_complete(GpuFrame *f, void *image, u32 pixel) {
    Job *j = (Job *)f;
    pthread_mutex_lock(&mu);
    j->image = image, j->pixel = pixel, j->ready = 1;
    pthread_mutex_unlock(&mu);
    pc_kick();
}
void gpu_poll(void) {
    for (Job *j = jobs; j < jobs + 3; j++) {
        if (!j->used)
            continue;
        pthread_mutex_lock(&mu);
        int ready = j->ready;
        j->ready = 0;
        pthread_mutex_unlock(&mu);
        if (!ready)
            continue;
        j->used = 0;
        if (j->generation != generation) {
            metal_publish(j->image, 0);
            continue;
        }
        if (!j->image) {
            fault(6, ~0u);
            continue;
        }
        if (!region()) {
            metal_publish(j->image, 0);
            fault(1, ~0u);
            continue;
        }
        metal_publish(j->image, 1);
        publish(0x180, j->frame.read ? j->pixel : 0);
        publish(0x100, g.head);
        g.status = 1, g.pending |= 1;
        irq();
    }
}
void gpu_drain(void) {
    for (Job *j = jobs; j < jobs + 3; j++)
        while (j->used) {
            gpu_poll();
            if (j->used) usleep(1000);
        }
}
static u32 reg(u32 off) {
    switch (off) {
    case 0: return 0x44334653;
    case 4: return 0x10000;
    case 8: return GPU_OPS;
    case 0xc: return g.pci;
    case 0x10: return g.base;
    case 0x14: return g.base >> 32;
    case 0x1c: return g.status;
    case 0x24: return g.error;
    case 0x28: return g.bad;
    case 0x2c: return g.pending;
    case 0x30: return g.enable;
    case 0x34: return GPU_BYTES;
    }
    return 0;
}
void gpu_mmio(u32 off, void *b, int n, int wr, int master) {
    if (n != 4 || (off & 3)) {
        if (!wr && n > 0) memset(b, 0, n);
        return;
    }
    u32 v;
    if (!wr) {
        v = reg(off);
        memcpy(b, &v, 4);
        return;
    }
    memcpy(&v, b, 4);
    switch (off) {
    case 0x10: if (!g.status) g.base = (g.base & ~0xffffffffull) | v; break;
    case 0x14: if (!g.status) g.base = (u32)g.base | (u64)v << 32; break;
    case 0x18:
        if (v == 2) gpu_reset(g.cpu, g.pci);
        if (v == 1 && !g.status) enable(master);
        break;
    case 0x20: kick(v, master); break;
    case 0x2c: g.pending &= ~v; irq(); break;
    case 0x30: if (g.pci) g.enable = v & 3, irq(); break;
    }
}
#ifdef GPU_TEST
void gpu_test_head(u32 head) { g.head = head; }
#endif

/* ---- suspend ---- */
typedef struct {
    u32 pci, head, status, error, bad, pending, enable;
    u32 pad;
    u64 base, generation;
} SavedGpu;
static void gpu_wait(void) {
    for (;;) {
        int busy = 0;
        for (int k = 0; k < 3; k++)
            busy |= jobs[k].used;
        if (!busy)
            break;
        gpu_poll();
        busy = 0;
        for (int k = 0; k < 3; k++)
            busy |= jobs[k].used;
        if (!busy)
            break;
        usleep(100);
    }
}
void gpu_save(Snap *s) {
    gpu_wait();
    SavedGpu v = {0};
    v.pci = g.pci, v.head = g.head, v.status = g.status, v.error = g.error, v.bad = g.bad;
    v.pending = g.pending, v.enable = g.enable, v.base = g.base, v.generation = generation;
    SNAP_PUT(s, "gpu.regs", v); // the renderer (render_save) belongs to the display device and is saved by suspend.c
}
void gpu_load(Snap *s) {
    gpu_wait();
    SavedGpu v;
    if (SNAP_GET(s, "gpu.regs", v)) {
        CPU *c = g.cpu;
        g = (typeof(g)){.cpu = c, .pci = v.pci, .base = v.base, .head = v.head, .status = v.status,
                        .error = v.error, .bad = v.bad, .pending = v.pending, .enable = v.enable};
        generation = v.generation;
        for (int k = 0; k < 3; k++)
            jobs[k].used = jobs[k].ready = 0;
        irq();
    }
}
