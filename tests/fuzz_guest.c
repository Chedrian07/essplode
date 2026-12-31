// SPDX-License-Identifier: GPL-3.0-only
// make build/fuzz_guest && build/fuzz_guest [seconds]
#include "../src/guest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern int guest_test_share_starts, guest_test_share_done, guest_test_drop_pending, guest_test_drop_max, guest_test_drop_starts, guest_test_drop_done, guest_test_drop_allocs, guest_test_drop_frees; // guest.c with GUEST_TEST
int guest_test_share_busy(void), guest_test_drops_busy(void);
static unsigned long long rng = 0x9e3779b97f4a7c15ULL; // fixed seed: the same sequence every run
static unsigned long long total_bytes;
static long total_clips, total_big;
static unsigned clip_hash;
static const char *bad;
static char lastclip[128];
static int load(const int *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
static unsigned rnd(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return (rng * 0x2545f4914f6cdd1dULL) >> 32;
}
static int ri(int n) { return n > 0 ? (int)(rnd() % (unsigned)n) : 0; }
static int hit(int pct) { return ri(100) < pct; }
static void onclip(const char *s) {
    size_t n = strlen(s);
    if (n > GUEST_CLIP_MAX)
        bad = "clip callback longer than the maximum payload";
    for (size_t i = 0; i < n; i++)
        clip_hash = clip_hash * 33 + (unsigned char)s[i];
    total_clips++;
    if (n < sizeof lastclip) {
        memcpy(lastclip, s, n + 1);
    }
    char *copy = malloc(n + 1);
    if (copy) {
        memcpy(copy, s, n + 1);
        free(copy);
    }
}
static const char *broken(void) {
    int b = guest_test_drops_busy(), p = load(&guest_test_drop_pending);
    if (bad)
        return bad;
    if (b < 0)
        return "drops_busy negative";
    if (b > 64)
        return "drops_busy over its cap";
    if (p < 0 || p > 64)
        return "drop pending out of range";
    if (load(&guest_test_drop_max) > 64)
        return "drop pending maximum over its cap";
    return 0;
}
static void dump(const u8 *p, int n, long iter, const char *why) {
    int shown = n < 8192 ? n : 8192;
    fprintf(stderr, "FUZZ_GUEST FAIL iter %ld: %s\nstream (%d bytes):", iter, why, n);
    for (int i = 0; i < shown; i++)
        fprintf(stderr, " %02x", p[i]);
    if (shown < n)
        fprintf(stderr, " ...");
    fprintf(stderr, "\n");
}
static int drained(int ms) {
    for (int i = 0; i <= ms * 5; i++) {
        if (!load(&guest_test_drop_pending) && !guest_test_drops_busy() && !guest_test_share_busy() && load(&guest_test_share_starts) == load(&guest_test_share_done))
            return 1;
        usleep(200);
    }
    return 0;
}
static void fill(u8 *p, int n, int mode) {
    static const char alnum[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    static const char text[] = "abcXYZ 019\n\t/._-";
    static const u8 interesting[] = {0, 1, 7, 10, 13, 32, 127, 128, 255, 'a', '/', '.', 'b'};
    for (int i = 0; i < n; i++) {
        if (mode == 0)
            p[i] = rnd();
        else if (mode == 1)
            p[i] = alnum[ri((int)sizeof alnum - 1)];
        else if (mode == 2)
            p[i] = text[ri((int)sizeof text - 1)];
        else
            p[i] = interesting[ri((int)sizeof interesting)];
    }
}
static int genpay(int type, u8 *p, int cap) {
    static const char alnum[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    int n = 0;
    if (type == GUEST_TYPE_DONE) {
        if (hit(45)) { // a seven-byte batch id, valid or one bad byte away
            n = 7;
            p[0] = 'b';
            for (int i = 1; i < 7; i++)
                p[i] = alnum[ri((int)sizeof alnum - 1)];
            if (hit(40)) {
                static const u8 badb[] = {0, 0, '/', '.', '-', 255, ' '};
                p[ri(7)] = badb[ri((int)sizeof badb)];
            } else if (hit(10))
                p[0] = 'x';
        } else if (hit(50)) {
            n = ri(18);
            fill(p, n, hit(50) ? 1 : 0);
        } else {
            static const char *ids[] = {"b123456", "b12345", "b1234567", "b../../", "b12 456", "", "done"};
            const char *s = ids[ri((int)(sizeof ids / sizeof *ids))];
            n = (int)strlen(s);
            memcpy(p, s, n);
        }
    } else if (type == GUEST_TYPE_SHARE) {
        if (hit(70))
            n = 0;
        else if (hit(50)) {
            memcpy(p, "1", 1);
            n = 1;
        } else {
            n = ri(10);
            fill(p, n, 0);
        }
    } else if (type == GUEST_TYPE_POS) {
        if (hit(45))
            n = 0;
        else if (hit(65)) {
            n = snprintf((char *)p, cap, "%d %d", ri(8000) - 1000, ri(5000) - 500);
            if (n >= cap)
                n = cap - 1;
        } else {
            n = ri(12);
            fill(p, n, 0);
        }
    } else if (type == GUEST_TYPE_CLIP) {
        int m = ri(100);
        n = m < 8 ? 0 : m < 70 ? ri(40) : m < 93 ? 40 + ri(500) : 500 + ri(6000);
        if (n > cap)
            n = cap;
        fill(p, n, ri(4));
    } else if (type == GUEST_TYPE_DROP) {
        if (hit(70)) {
            n = snprintf((char *)p, cap, "%d %d\nb%06d\nfile%d.txt", ri(65536), ri(65536), ri(1000000), ri(1000));
            if (n >= cap)
                n = cap - 1;
        } else {
            n = ri(80);
            fill(p, n, 2);
        }
    } else {
        n = ri(32);
        fill(p, n, ri(4));
    }
    return n < 0 ? 0 : n;
}
static int gentype(void) {
    static const int types[] = {GUEST_TYPE_CLIP, GUEST_TYPE_DROP, GUEST_TYPE_DONE, GUEST_TYPE_SHARE, GUEST_TYPE_POS, GUEST_TYPE_CLIP, GUEST_TYPE_CLIP, GUEST_TYPE_DONE, GUEST_TYPE_POS, GUEST_TYPE_SHARE, 0, 5, 9, 255};
    return hit(88) ? types[ri((int)(sizeof types / sizeof *types))] : ri(256);
}
static unsigned wildlen(void) {
    static const unsigned wild[] = {0, 1, 2, 3, 5, 7, 8, 64, 0xffffu, 0x100000u, 0x100001u, 0x100005u, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0xffffffffu};
    return hit(75) ? wild[ri((int)(sizeof wild / sizeof *wild))] : rnd();
}
static void putlen(u8 *p, unsigned v) {
    p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}
#define STREAM_MAX (2 << 20)
static u8 stream[STREAM_MAX], paybuf[8192];
static int starts[64], nstarts;
static int build_valid(void) {
    int at = 0, frames = 1 + ri(6);
    nstarts = 0;
    for (int f = 0; f < frames; f++) {
        int type = gentype(), n = genpay(type, paybuf, sizeof paybuf);
        if (at + 5 + n > STREAM_MAX)
            break;
        if (nstarts < 64)
            starts[nstarts++] = at;
        putlen(stream + at, (unsigned)n);
        stream[at + 4] = type;
        memcpy(stream + at + 5, paybuf, n);
        at += 5 + n;
    }
    return at;
}
static int mutate(int n) {
    static const u8 interesting[] = {0, 1, 2, 7, 8, 10, 32, 127, 128, 255, 'b', '/', '.'};
    if (!n)
        return n;
    int k = 1 + ri(16);
    for (int i = 0; i < k; i++) {
        int c = ri(100), at = ri(n);
        if (c < 40)
            stream[at] ^= 1 << ri(8);
        else if (c < 70)
            stream[at] = interesting[ri((int)sizeof interesting)];
        else if (c < 85)
            stream[at] = rnd();
        else if (c < 95 && nstarts) {
            int s = starts[ri(nstarts)];
            if (s + 5 <= n) {
                if (hit(60))
                    putlen(stream + s, wildlen());
                else
                    stream[s + 4] = gentype();
            }
        } else if (n > 1) {
            int j = ri(n);
            u8 t = stream[at];
            stream[at] = stream[j], stream[j] = t;
        }
    }
    if (hit(12))
        n = ri(n + 1);
    if (hit(12)) {
        int add = ri(129);
        if (add > STREAM_MAX - n)
            add = STREAM_MAX - n;
        fill(stream + n, add, ri(4));
        n += add;
    }
    return n;
}
static int build_random(void) {
    int n = ri(600);
    fill(stream, n, ri(4));
    if (n >= 5 && hit(65)) {
        putlen(stream, hit(60) ? wildlen() : (unsigned)ri(700));
        stream[4] = gentype();
    }
    return n;
}
static int build_big(void) { // rarely: a maximum-size payload delivered whole, or one just over that skipped whole, then a valid frame
    total_big++;
    int at = 5;
    if (hit(50)) {
        putlen(stream, GUEST_CLIP_MAX);
        stream[4] = hit(80) ? GUEST_TYPE_CLIP : gentype();
        memset(stream + at, 'b', GUEST_CLIP_MAX);
        at += GUEST_CLIP_MAX;
    } else {
        unsigned over = GUEST_CLIP_MAX + 1 + ri(4096);
        putlen(stream, over);
        stream[4] = gentype();
        memset(stream + at, 'y', over);
        at += over;
        for (int i = 0; i < 32; i++)
            stream[5 + ri((int)over)] = rnd();
    }
    int type = gentype(), n = genpay(type, paybuf, sizeof paybuf);
    if (at + 5 + n > STREAM_MAX)
        return at;
    putlen(stream + at, (unsigned)n);
    stream[at + 4] = type;
    memcpy(stream + at + 5, paybuf, n);
    return at + 5 + n;
}
static int build(void) {
    int m = ri(2000);
    if (m < 1000)
        return build_valid();
    if (m < 1700)
        return mutate(build_valid());
    if (m < 1999)
        return build_random();
    return build_big();
}
static void feed(const u8 *p, int n) {
    if (!n) {
        guest_rx(p, 0);
        return;
    }
    for (int at = 0; at < n;) {
        int left = n - at, c = ri(100), m;
        if (c < 20)
            m = 1;
        else if (c < 40)
            m = 1 + ri(8);
        else if (c < 60)
            m = 1 + ri(64);
        else if (c < 80)
            m = left;
        else
            m = 1 + ri(left);
        if (m > left)
            m = left;
        if (hit(1))
            guest_parser_reset();
        guest_rx(p + at, m);
        at += m;
        if (broken())
            return;
    }
}
static double elapsed(struct timespec *t0) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0->tv_sec) + (t.tv_nsec - t0->tv_nsec) / 1e9;
}
static int putframe(u8 *p, int type, const void *payload, int n) {
    putlen(p, (unsigned)n);
    p[4] = type;
    memcpy(p + 5, payload, n);
    return 5 + n;
}
int main(int argc, char **argv) {
    double secs = 10;
    if (argc > 1) {
        secs = atof(argv[1]);
        if (!(secs > 0))
            secs = 10;
    }
    unsetenv("SHARE"); // no share answers: check_share runs, but queues nothing to a guest that is not there
    guest_set_clip_cb(onclip);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long iter = 0;
    while (elapsed(&t0) < secs) {
        if (hit(20))
            guest_parser_reset();
        int n = build();
        total_bytes += (unsigned)n;
        feed(stream, n);
        const char *why = broken();
        if (why) {
            dump(stream, n, iter, why);
            return 1;
        }
        if (++iter % 128 == 0) {
            if (!drained(2000)) {
                dump(stream, n, iter, "async share/drop work did not drain");
                return 1;
            }
            if (guest_test_drops_busy()) {
                dump(stream, n, iter, "drops_busy not zero after draining");
                return 1;
            }
        }
    }
    if (!drained(5000)) {
        fprintf(stderr, "FUZZ_GUEST FAIL: async share/drop work did not drain at the end\n");
        return 1;
    }
    if (guest_test_drops_busy()) {
        fprintf(stderr, "FUZZ_GUEST FAIL: drops_busy %d at the end, want 0\n", guest_test_drops_busy());
        return 1;
    }
    guest_reset(); // the directed checks below start from a clean parser
    u8 f[32];
    long clips0 = total_clips;
    int n = putframe(f, GUEST_TYPE_CLIP, "ok", 2);
    for (int i = 0; i < n; i++)
        guest_rx(f + i, 1);
    if (total_clips != clips0 + 1 || strcmp(lastclip, "ok")) {
        fprintf(stderr, "FUZZ_GUEST FAIL: parser did not resync to a plain clip frame\n");
        return 1;
    }
    {
        static const u8 nulid[7] = {'b', '1', 0, 'x', 'y', 'z', 'w'};
        int allocs0 = load(&guest_test_drop_allocs);
        n = putframe(f, GUEST_TYPE_DONE, nulid, 7);
        for (int i = 0; i < n; i++)
            guest_rx(f + i, 1);
        if (guest_test_drops_busy() || load(&guest_test_drop_allocs) != allocs0) {
            fprintf(stderr, "FUZZ_GUEST FAIL: a DONE id with a NUL byte moved drops_busy or allocated work\n");
            return 1;
        }
    }
    n = putframe(f, GUEST_TYPE_POS, "", 0);
    guest_rx(f, n);
    if (!guest_pos_ok()) {
        fprintf(stderr, "FUZZ_GUEST FAIL: an empty POS frame did not set pos_ok\n");
        return 1;
    }
    printf("FUZZ_GUEST OK %ld iterations %llu stream bytes %ld clips %ld big drops-done %d hash %08x\n", iter, total_bytes, total_clips, total_big, load(&guest_test_drop_done), clip_hash);
    return 0;
}
