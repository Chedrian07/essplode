// SPDX-License-Identifier: GPL-3.0-only
#include "gpu_test.h"
#include "../src/snap.h"
#include <stdlib.h>
#include <sys/mman.h>
#include <pthread.h>
#include <unistd.h>

void gpu_test_head(u32);
static GpuFrame *job;
static int shown, dropped, submitted;
void metal_submit(GpuFrame *f) { job = f; submitted++; }
void metal_publish(void *image, int show) {
    if (image) {
        if (show) shown++;
        else dropped++;
    }
}
static void finish(void) {
    int n = writes;
    gpu_complete(job, job, 0xff201008);
    assert(writes == n && rd(0x1c) == 2);
    gpu_poll();
    assert(rd(0x1c) == 1 && rd(0x2c) == 1 && written == n + 2 && writes == written);
}
static void fault(u32 code, u32 slot) {
    assert(rd(0x1c) == 3 && rd(0x24) == code && rd(0x28) == slot && (rd(0x2c) & 2));
    wr(0x20, 0);
    assert(rd(0x24) == code && rd(0x28) == slot);
}
static void setup_tests(void) {
    gpu_reset(&cpu, 0);
    assert(rd(0) == 0x44334653 && rd(4) == 0x10000 && rd(8) == 0x3fffffff && !rd(12) && rd(0x34) == GPU_BYTES);
    wr(0x30, ~0u), wr(0x20, 5);
    assert(!rd(0x30) && !rd(0x1c) && !rd(0x18) && !rd(0x20) && !rd(0x38) && !rd(1));
    u64 x = ~0ull;
    gpu_mmio(0, &x, 8, 0, 1);
    assert(!x);
    x = 1;
    gpu_mmio(0x18, &x, 1, 1, 1);
    assert(!rd(0x1c));
    gpu_mmio(0x18, &x, 4, 1, 0);
    fault(1, ~0u);
    u64 bad[] = {1, 12288, 0x80000000, 0xfffff000, ~4095ull};
    for (int i = 0; i < 5; i++) {
        wr(0x18, 2), setup(bad[i]);
        fault(1, ~0u);
    }
    cpu.rom_pa = 0x15000, cpu.rom_size = 4096;
    wr(0x18, 2), setup(4096), fault(1, ~0u);
    cpu.rom_size = 0, cpu.fb_pa = 8192, cpu.fb_size = 4096;
    wr(0x18, 2), setup(4096), fault(1, ~0u);
    cpu.fb_size = 0;
    header[1023] = 1;
    wr(0x18, 2), setup(4096), fault(1, ~0u);
    assert(!writes && !submitted);
    reset();
    wr(0x10, 0), wr(0x14, 1);
    assert(rd(0x10) == 4096 && !rd(0x14));
    u64 high = 1ull << 32;
    cpu.ram = mmap(NULL, high + GPU_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(cpu.ram != MAP_FAILED);
    cpu.hi_size = GPU_BYTES;
    wr(0x18, 2), setup(high);
    u32 *p = (u32 *)(cpu.ram + high);
    p[0] = triangle(p + 1024, 0, 0, 0);
    wr(0x20, 5), finish();
    assert(p[32] == 5 && p[64] == 5 && !p[96]);
    munmap(cpu.ram, high + GPU_BYTES);
    cpu.ram = ram, cpu.hi_size = 0;
}
static void replay(void) {
    gpu_reset(&cpu, 1);
    reset();
    assert(rd(12) == 1);
    u32 head = 0;
    for (int i = 0; i < 12; i++) {
        u32 next = triangle(ring, head, i % 6, i >= 6);
        assert(!memcmp(ring + head * 16, "\1\0\0\0\10\20\40\377", 8));
        int n = submitted;
        kick(next);
        assert(submitted == n + 1 && header[32] == next && header[64] == head && rd(0x1c) == 2);
        memset(ring, 255, 16384);
        assert(job->nvert == 6 && job->ndraw == 2 && job->read == (i >= 6));
        assert(job->vert[2].x == (i % 6 - 2) * .125f && job->vert[0].color == 0xff0000ff && job->vert[5].x == -1);
        assert(job->draw[1].first == 3 && job->draw[0].state.mask == 15 && job->draw[1].state.tint == ~0u);
        finish();
        assert(!level && header[64] == next && header[96] == (i >= 6 ? 0xff201008 : 0));
        wr(0x30, ~0u);
        assert(level && rd(0x30) == 3);
        wr(0x2c, 2);
        assert(level);
        wr(0x2c, 1);
        assert(!level);
        wr(0x30, 0);
        head = next;
    }
    reset();
    gpu_test_head(~1u);
    kick(triangle(ring, ~1u, 0, 0));
    finish();
    assert(header[64] == 3);
    reset();
    memset(ring, 0, 16384);
    ring[0] = 1;
    for (int i = 1; i < 254; i++) ring[16*i] = 29;
    ring[254*16] = 2, ring[255*16] = 3;
    kick(256), finish();
    assert(header[64] == 256);
    int n = submitted, w = writes;
    reset(), kick(257), fault(2, ~0u);
    reset(), kick(0), fault(2, ~0u);
    reset(), wr(0x20, 5), fault(2, ~0u);
    reset(), gpu_test_head(~1u);
    triangle(ring, ~1u, 0, 0);
    ring[15] = 1;
    kick(3), fault(3, 2);
    assert(submitted == n && writes == w);
    reset(), kick(triangle(ring, 0, 0, 0));
    wr(0x30, 2), kick(5), fault(2, ~0u);
    assert(level);
    w = writes;
    gpu_complete(job, job, 0), gpu_poll();
    assert(writes == w && !header[64] && dropped == 1);
    reset(), kick(triangle(ring, 0, 0, 0));
    gpu_complete(job, NULL, 0), gpu_poll(), fault(6, ~0u);
    assert(!header[64]);
    GpuFrame *old[3];
    for (int i = 0; i < 3; i++) {
        reset(), kick(triangle(ring, 0, 0, 0));
        assert(rd(0x1c) == 2);
        old[i] = job;
    }
    reset(), kick(5), fault(6, ~0u);
    reset();
    w = writes;
    for (int i = 2; i >= 0; i--) gpu_complete(old[i], old[i], 0);
    gpu_poll();
    assert(dropped == 4 && writes == w && rd(0x1c) == 1 && !header[64]);
}
static void *late(void *arg) {
    GpuFrame *f = arg;
    usleep(100);
    assert(f->upload[0] == (u8)f->clear && f->upload[65535] == (u8)f->clear);
    gpu_complete(f, f, f->clear);
    return NULL;
}
static void ordering(void) {
    u32 slots[][16] = {{1}, {17, 1, 0, 128, 128}, {2}, {30}, {3}};
    for (int i = 1; i <= 128; i++) {
        reset();
        slots[0][1] = i;
        memcpy(ring, slots, sizeof slots);
        memset(upload, i, 65536);
        kick(5);
        assert(rd(0x1c) == 2);
        pthread_t thread;
        assert(!pthread_create(&thread, NULL, late, job));
        memset(upload, ~i, 65536);
        if (i & 1) {
            reset();
            kick(5);
            gpu_complete(job, job, i+1);
        }
        for (int k = 0; rd(0x1c) == 2 && k < 10000; k++)
            gpu_poll(), usleep(10);
        assert(!pthread_join(thread, NULL));
        gpu_poll();
        assert(header[64] == 5 && header[96] == i + (i & 1) && rd(0x1c) == 1);
    }
}
static u32 seed = 12345;
static u32 random32(void) {
    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
    return seed;
}
static GpuFrame frame;
static void decoder(void) {
    u32 half = bits(.5f), one = bits(1), neg = bits(-1), bad;
    u32 sample[][16] = {
        {1}, {5, 1, 2, 320, 240}, {6, 3, 4, 100, 100}, {7, one, 0, 0, one, half, 0}, {8, 123},
        {9, 1}, {10, 2}, {11, 1}, {12, 9}, {13, 2, 1}, {14, 1}, {15, 1, 0, 3}, {16, 1, 72, 3},
        {17, 1, 80, 1, 1}, {18, 1}, {19, 1}, {20, 1}, {21, 1}, {22, 1}, {27}, {29}, {4}, {28},
        {23, 0, 3}, {24, 0, 3}, {25, neg, one, one, neg, 0, ~0u},
        {26, neg, one, one, neg, 0, ~0u, 0, 0, one, one}, {2}, {30, 639, 479}, {3}
    };
    enum { N = sizeof sample / 64 };
    u32 slots[256][16];
    reset();
    memcpy(ring, sample, sizeof sample);
    memcpy(upload, (GpuVertex[]){{.x = 1}, {.y = 1}, {.x = -1}}, 72);
    memcpy(upload + 72, (u16[]){2, 1, 0}, 6);
    upload[80] = 247;
    kick(N);
    assert(rd(0x1c) == 2);
    memcpy(frame.upload, upload, 65536);
    memset(upload, 0, 65536);
    assert(job->upload[80] == 247 && job->nvert == 21 && job->ndraw == 5);
    GpuState s = job->draw[2].state;
    assert(s.mode == 1 && s.tex == 1 && s.depth == 2 && s.write && s.mask == 9 && s.filter && s.address);
    assert(s.view.w == 320 && s.clip.y == 4 && s.tint == 123 && s.blend && s.cull == 2 && s.front);
    assert(job->vert[3].x == 1.5f && job->vert[6].x == -.5f && !job->draw[3].state.tex && job->draw[4].state.tex);
    assert(job->vert[20].u == 1 && job->vert[20].v == 0 && job->vert[20].y == 1);
    finish();
    upload[72] = 3;
    int n = submitted;
    reset(), kick(N), fault(5, 24);
    assert(n == submitted && !header[32]);
#define BAD(i,j,v,code) do { memcpy(slots, sample, sizeof sample); slots[i][j] = v; \
    assert(gpu_decode(&frame, slots, N, &bad) == code && bad == i); } while (0)
    BAD(0,0,31,3); BAD(1,1,~0u,5); BAD(3,2,0x7fc00000,5); BAD(5,1,3,5); BAD(8,1,16,5);
    BAD(11,3,~0u,5); BAD(12,2,73,5); BAD(13,3,0x80000000,5); BAD(14,1,2,4); BAD(19,0,28,4);
    BAD(23,1,~0u,5); BAD(24,2,2,5); BAD(25,2,neg,5); BAD(26,7,0x7f800000,5); BAD(28,2,480,5);
    assert(gpu_decode(&frame, sample, N-1, &bad) == 4 && bad == ~0u);
    frame.upload[0] = 0;
    memcpy(frame.upload, &(float){4096}, 4);
    assert(gpu_decode(&frame, sample, N, &bad) == 5 && bad == 23);
    memset(frame.upload, 0, 65536);
    u32 limit[][16] = {{1}, {15,1,0,1}, {16,1,0,32768}, {18,1}, {19,1}, {14,2},
                       {24,0,32768}, {24,0,32768}, {2}, {3}};
    assert(!gpu_decode(&frame, limit, 10, &bad) && frame.nvert == 65536);
    limit[8][0] = 4;
    assert(gpu_decode(&frame, limit, 10, &bad) == 5 && bad == 8);
    int valid = 0;
    for (int t = 0; t < 150000; t++) {
        u32 count = N;
        if (t % 3 == 0) {
            count = 1 + random32() % 256;
            for (u32 i = 0; i < count; i++)
                for (int k = 0; k < 16; k++) slots[i][k] = random32();
        } else {
            memcpy(slots, sample, sizeof sample);
            if (t & 1) triangle(slots[0], 0, t % 6, 1), count = 6;
            memset(frame.upload, 0, 96);
            int changes = 1 + random32() % 5;
            while (changes--) {
                int i = random32() % count, k = random32() % 16;
                if (k < 3) frame.upload[random32() % 96] ^= random32();
                else slots[i][k < 6 ? 0 : k-6] ^= random32() & 1 ? random32() : 1u << (random32() % 32);
            }
        }
        int err = gpu_decode(&frame, slots, count, &bad);
        assert(err ? (err >= 3 && err <= 5 && (bad < count || bad == ~0u)) : frame.nvert <= 65536 && frame.ndraw <= count);
        valid += !err;
    }
    printf("150000 random and mutated batches (%d accepted)\n", valid);
}
static void *save_late(void *a) {
    GpuFrame *f = a;
    usleep(1000);
    gpu_complete(f, f, 0x12345678);
    return 0;
}
static void snapshot(void) {
    char path[] = "build/gpu_snapXXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    reset();
    wr(0x30, 3);
    kick(triangle(ring, 0, 0, 0));
    pthread_t t;
    assert(!pthread_create(&t, 0, save_late, job));
    Snap *s = snap_create(path);
    assert(s);
    gpu_save(s); // waits for the late completion and publishes it
    assert(!pthread_join(t, 0));
    assert(!snap_close(s));
    u32 base = rd(0x10), head = header[32], status = rd(0x1c), pending = rd(0x2c), enable = rd(0x30), err = rd(0x24), bad = rd(0x28), ver = gpu_pending();
    assert(status == 1 && pending == 1 && enable == 3 && ver);
    gpu_reset(&cpu, 0);
    assert(!rd(0x10) && !rd(0x1c) && !rd(0x2c) && !rd(0x30));
    s = snap_open(path);
    assert(s);
    gpu_load(s);
    snap_close(s);
    unlink(path);
    assert(rd(0x10) == base && rd(0x1c) == status && rd(0x24) == err && rd(0x28) == bad);
    assert(rd(0x2c) == pending && rd(0x30) == enable && header[32] == head && gpu_pending() && level);
}
int main(void) {
    setup_tests(), replay(), decoder(), ordering(), snapshot();
    printf("SF3D queue and all 30 commands OK (%d frames shown)\n", shown);
    return 0;
}
