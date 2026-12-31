// SPDX-License-Identifier: GPL-3.0-only
// The machine's screen for Essplode while the machine's own window is not open yet (SF_INSIDE=1): shared memory named after the
// process, "/cumpute.PID", which is there exactly as long as the window stays inside. app/Live.swift reads it. The pixels are only
// written while Essplode asks for them, and only when they changed.
#ifndef LIVE_H
#define LIVE_H
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define LIVE_MAGIC 0x314d5543u // "CUM1"
#define LIVE_PIXELS 16384      // where they start: rows of w * 4 bytes, BGRA, all opaque
#define LIVE_MAX_W 4096
#define LIVE_MAX_H 2304
#define LIVE_SIZE (LIVE_PIXELS + (size_t)LIVE_MAX_W * LIVE_MAX_H * 4)
#define LIVE_WANTED 1000000000ull // ns that a request lasts
typedef struct {
    _Atomic uint32_t magic; // written last
    uint32_t w, h;
    _Atomic uint32_t seq;    // odd while a picture is being written, 0 before the first
    _Atomic uint64_t wanted; // when Essplode last asked, CLOCK_UPTIME_RAW in ns
} Live;
static inline void live_name(char name[32], int pid) { snprintf(name, 32, "/cumpute.%d", pid); }
static inline Live *live_open(void) { // the writer's side; the pages take memory once they are used
    char name[32];
    live_name(name, getpid());
    shm_unlink(name); // left by an earlier process of this number
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return NULL;
    void *p = ftruncate(fd, LIVE_SIZE) ? MAP_FAILED : mmap(NULL, LIVE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        shm_unlink(name);
        return NULL;
    }
    atomic_store_explicit(&((Live *)p)->magic, LIVE_MAGIC, memory_order_release);
    return p;
}
static inline void live_close(Live *l) {
    char name[32];
    live_name(name, getpid());
    shm_unlink(name);
    if (l)
        munmap(l, LIVE_SIZE);
}
static inline int live_wanted(Live *l, uint64_t now) {
    uint64_t t = atomic_load_explicit(&l->wanted, memory_order_relaxed);
    return t && now < t + LIVE_WANTED;
}
static inline int live_same(const uint32_t *a, const uint32_t *b, int n) { // the fourth byte is padding in a guest's picture
    uint32_t d = 0;
    for (int x = 0; x < n; x++)
        d |= (a[x] ^ b[x]) << 8;
    return !d;
}
static inline int live_put(Live *l, const uint8_t *p, int w, int h, int pitch) { // 1: it was news
    if (w < 1 || h < 1 || w > LIVE_MAX_W || h > LIVE_MAX_H)
        return 0;
    uint8_t *to = (uint8_t *)l + LIVE_PIXELS;
    size_t row = (size_t)w * 4;
    uint32_t seq = atomic_load_explicit(&l->seq, memory_order_relaxed);
    int y = 0;
    if (seq && l->w == (uint32_t)w && l->h == (uint32_t)h)
        while (y < h && live_same((const uint32_t *)(to + y * row), (const uint32_t *)(p + (size_t)y * pitch), w))
            y++;
    if (y == h)
        return 0;
    atomic_store_explicit(&l->seq, seq | 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    l->w = w, l->h = h;
    for (; y < h; y++) {
        const uint32_t *from = (const uint32_t *)(p + (size_t)y * pitch);
        uint32_t *d = (uint32_t *)(to + y * row);
        for (int x = 0; x < w; x++)
            d[x] = from[x] | 0xff000000u;
    }
    atomic_thread_fence(memory_order_seq_cst);
    atomic_store_explicit(&l->seq, (seq | 1) + 1 ? (seq | 1) + 1 : 2, memory_order_release);
    return 1;
}
#endif
