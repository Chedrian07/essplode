// SPDX-License-Identifier: GPL-3.0-only
#include "../src/snap.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct { char tag[64]; uint64_t start, hdr, off, len; } Rec;
typedef struct { Rec *r; size_t nr, cap; } Model;

#define WORKCAP 65536
#define SENTINEL 0xa5

static char *path;
static unsigned char *seed, *work;
static size_t seedlen;
static Model seedm, curm;
static size_t *hot, nhot, hotcap;
static uint64_t rngstate;
static unsigned long long iters;
static const char *cur = "init";
static char tag63[64], taglong[101];

static void failf(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void failf(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "fuzz_snap: iter %llu case %s: ", iters, cur);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\nfailing input left at %s\n", path ? path : "(none)");
    abort();
}

static void *xalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p)
        failf("out of memory allocating %zu bytes", n);
    return p;
}

static uint64_t rng(void) {
    uint64_t z = (rngstate += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static size_t below(size_t n) {
    return n ? (size_t)(rng() % n) : 0;
}

static uint64_t rd64(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static void wr64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++)
        p[i] = (unsigned char)(v >> (8 * i));
}

static int model_parse(const unsigned char *p, size_t n, Model *m) {
    static const char magic[8] = "SFSNAP1\n";
    m->nr = 0;
    if (n < 8 || memcmp(p, magic, 8))
        return 0;
    for (size_t at = 8; at < n;) {
        size_t room = n - at < 64 ? n - at : 64, tl = 0;
        while (tl < room && p[at + tl])
            tl++;
        if (tl == room)
            return 0;
        size_t hdr = at + tl + 1;
        if (hdr > n || n - hdr < 8)
            return 0;
        uint64_t len = rd64(p + hdr);
        size_t data = hdr + 8;
        if (len > n - data)
            return 0;
        if (m->nr == m->cap) {
            size_t nc = m->cap ? m->cap * 2 : 16;
            Rec *r = realloc(m->r, nc * sizeof *r);
            if (!r)
                failf("out of memory growing model");
            m->r = r, m->cap = nc;
        }
        Rec *r = &m->r[m->nr++];
        memset(r, 0, sizeof *r);
        memcpy(r->tag, p + at, tl + 1);
        r->start = at, r->hdr = hdr, r->off = data, r->len = len;
        at = data + (size_t)len;
    }
    return 1;
}

static Rec *model_find(Model *m, const char *tag) {
    for (size_t i = 0; i < m->nr; i++)
        if (!strcmp(m->r[i].tag, tag))
            return &m->r[i];
    return NULL;
}

static void write_work(const unsigned char *p, size_t n) {
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0)
        failf("open %s: %s", path, strerror(errno));
    for (size_t off = 0; off < n;) {
        ssize_t k = write(fd, p + off, n - off);
        if (k <= 0)
            failf("write %s: %s", path, strerror(errno));
        off += (size_t)k;
    }
    if (close(fd))
        failf("close %s: %s", path, strerror(errno));
}

static void unchanged(const unsigned char *b, size_t n, const char *tag, const char *what) {
    for (size_t i = 0; i < n; i++)
        if (b[i] != SENTINEL)
            failf("%s for tag %.63s touched buffer on failure (byte %zu)", what, tag, i);
}

static void expect_read(const unsigned char *p, Snap *s, Model *m, const char *tag, size_t off, size_t n) {
    Rec *e = model_find(m, tag);
    int should = e && off <= e->len && n <= e->len - off;
    size_t allocn = n <= WORKCAP ? (n ? n : 1) : 16;
    unsigned char *b = xalloc(allocn);
    memset(b, SENTINEL, allocn);
    int got = snap_read(s, tag, off, b, n);
    if (got != should)
        failf("snap_read(tag %.63s, off %zu, n %zu) = %d, model says %d (len %llu)", tag, off, n, got, should, e ? (unsigned long long)e->len : 0ull);
    if (should) {
        if (n && memcmp(b, p + e->off + off, n))
            failf("snap_read(tag %.63s, off %zu, n %zu) returned wrong bytes", tag, off, n);
    } else
        unchanged(b, allocn, tag, "snap_read");
    free(b);
}

static void expect_get(Snap *s, Model *m, const unsigned char *p, const char *tag, size_t n) {
    Rec *e = model_find(m, tag);
    int should = e && e->len == n;
    size_t allocn = n ? n : 1;
    unsigned char *b = xalloc(allocn);
    memset(b, SENTINEL, allocn);
    int got = snap_get(s, tag, b, n);
    if (got != should)
        failf("snap_get(tag %.63s, n %zu) = %d, model says %d (len %llu)", tag, n, got, should, e ? (unsigned long long)e->len : 0ull);
    if (should) {
        if (n && memcmp(b, p + e->off, n))
            failf("snap_get(tag %.63s, n %zu) returned wrong bytes", tag, n);
    } else
        unchanged(b, allocn, tag, "snap_get");
    free(b);
}

static void check_probe(const unsigned char *p, Snap *s, Model *m, const char *tag) {
    Rec *e = model_find(m, tag);
    size_t sz = snap_size(s, tag);
    if (sz != (e ? (size_t)e->len : 0))
        failf("snap_size(tag %.63s) = %zu, model says %llu", tag, sz, e ? (unsigned long long)e->len : 0ull);
    if (e) {
        size_t len = (size_t)e->len;
        expect_get(s, m, p, tag, len);
        expect_get(s, m, p, tag, len + 1);
        if (len)
            expect_get(s, m, p, tag, len - 1);
        size_t offs[] = {0, 1, len / 2, len ? len - 1 : 0, len, len + 1};
        for (size_t i = 0; i < sizeof offs / sizeof *offs; i++) {
            size_t off = offs[i];
            expect_read(p, s, m, tag, off, 0);
            expect_read(p, s, m, tag, off, 1);
        }
        expect_read(p, s, m, tag, 0, len);
        if (len > 1)
            expect_read(p, s, m, tag, 1, len - 1);
        expect_read(p, s, m, tag, len / 2, len / 2 + 1);
        expect_read(p, s, m, tag, (size_t)-1, 1);
        expect_read(p, s, m, tag, 1, (size_t)-1);
        expect_read(p, s, m, tag, (size_t)-1, (size_t)-1);
        for (int i = 0; i < 2; i++) {
            size_t off = len + 2 <= (size_t)-1 ? below(len + 2) : 0;
            size_t rn = below(len + 2);
            if (below(8) == 0)
                rn = (size_t)-1;
            expect_read(p, s, m, tag, off, rn);
        }
    } else {
        expect_get(s, m, p, tag, 0);
        expect_get(s, m, p, tag, 1);
        expect_get(s, m, p, tag, 17);
        expect_read(p, s, m, tag, 0, 0);
        expect_read(p, s, m, tag, 0, 1);
        expect_read(p, s, m, tag, (size_t)-1, (size_t)-1);
    }
}

static void check(const unsigned char *p, size_t n) {
    int ok = model_parse(p, n, &curm);
    Snap *s = snap_open(path);
    if (!ok) {
        if (s)
            failf("model rejects %zu-byte file but snap_open accepted it", n);
        return;
    }
    if (!s)
        failf("model accepts %zu-byte file but snap_open rejected it", n);
    const char *known[] = {"", "a", "dev.x", "pc.pit", "ram", "empty", "absent.zz", tag63, taglong};
    const char *probes[64];
    size_t np = 0;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        probes[np++] = known[i];
    for (size_t i = 0; i < curm.nr && i < 16 && np < sizeof probes / sizeof *probes; i++) {
        int seen = 0;
        for (size_t j = 0; j < np; j++)
            if (!strcmp(probes[j], curm.r[i].tag))
                seen = 1;
        if (!seen)
            probes[np++] = curm.r[i].tag;
    }
    if (curm.nr && np < sizeof probes / sizeof *probes) {
        const char *tag = curm.r[curm.nr - 1].tag;
        int seen = 0;
        for (size_t j = 0; j < np; j++)
            if (!strcmp(probes[j], tag))
                seen = 1;
        if (!seen)
            probes[np++] = tag;
    }
    for (size_t i = 0; i < np; i++)
        check_probe(p, s, &curm, probes[i]);
    if (snap_close(s))
        failf("snap_close of a loaded file failed");
}

static void addhot(size_t off) {
    if (off > seedlen)
        return;
    if (nhot == hotcap) {
        hotcap = hotcap ? hotcap * 2 : 256;
        hot = realloc(hot, hotcap * sizeof *hot);
        if (!hot)
            failf("out of memory growing offset table");
    }
    hot[nhot++] = off;
}

static size_t pickoff(size_t len) {
    if (!len)
        return 0;
    for (int i = 0; i < 8; i++)
        if (nhot && below(100) < 70) {
            size_t off = hot[below(nhot)];
            if (off < len)
                return off;
        }
    return below(len);
}

static size_t boundary(void) {
    if (seedm.nr && below(100) < 80) {
        Rec *r = &seedm.r[below(seedm.nr)];
        size_t vals[] = {(size_t)r->start, (size_t)r->hdr, (size_t)r->off, (size_t)r->off + (size_t)r->len};
        return vals[below(sizeof vals / sizeof *vals)];
    }
    return below(seedlen + 1);
}

static size_t insert_bytes(unsigned char *dst, size_t n, size_t at, const unsigned char *src, size_t m) {
    if (at > n)
        at = n;
    if (m > WORKCAP || n > WORKCAP - m)
        return n;
    memmove(dst + at + m, dst + at, n - at);
    memcpy(dst + at, src, m);
    return n + m;
}

static void flip(unsigned char *p, size_t n, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (n)
            p[pickoff(n)] ^= (unsigned char)(1u << below(8));
}

static const char *stratnames[] = {"flip", "byteset", "truncate", "dup-record", "insert-chunk", "delete", "overwrite", "length", "tag-swap", "append", "garbage"};

static size_t mutate(size_t n) {
    unsigned r = (unsigned)below(100);
    int si = r < 16 ? 0 : r < 28 ? 1 : r < 38 ? 2 : r < 48 ? 3 : r < 56 ? 4 : r < 64 ? 5 : r < 72 ? 6 : r < 80 ? 7 : r < 88 ? 8 : r < 96 ? 9 : 10;
    cur = stratnames[si];
    if (si == 0)
        flip(work, n, 1 + below(12));
    else if (si == 1) {
        for (size_t i = 0, c = 1 + below(8); i < c && n; i++)
            work[pickoff(n)] = below(3) ? (unsigned char)rng() : (below(2) ? 0 : 0xff);
    } else if (si == 2) {
        size_t nl = boundary();
        if (nl < n)
            n = nl;
    } else if (si == 3) {
        Rec *rec = &seedm.r[below(seedm.nr)];
        n = insert_bytes(work, n, boundary(), seed + rec->start, (size_t)(rec->off + rec->len - rec->start));
    } else if (si == 4) {
        size_t at = pickoff(n), src = below(seedlen), m = 1 + below(64);
        if (m > seedlen - src)
            m = seedlen - src;
        n = insert_bytes(work, n, at, seed + src, m);
    } else if (si == 5) {
        if (n) {
            size_t a = pickoff(n), b = a + below(65);
            if (b > n)
                b = n;
            memmove(work + a, work + b, n - b);
            n -= b - a;
        }
    } else if (si == 6) {
        if (n && seedlen) {
            size_t dst = pickoff(n), src = below(seedlen), m = 1 + below(64);
            if (m > seedlen - src)
                m = seedlen - src;
            if (m > n - dst)
                m = n - dst;
            memcpy(work + dst, seed + src, m);
        }
    } else if (si == 7) {
        Rec *rec = &seedm.r[below(seedm.nr)];
        uint64_t left = seedlen - (rec->hdr + 8);
        uint64_t vals[] = {0, 1, 7, 8, 9, ~(uint64_t)0, ~(uint64_t)0 - 7, 1ull << 63, seedlen, seedlen + 1, left, left + 1, left - 1, 4096, 0xffffffffull, rng()};
        if (rec->hdr + 8 <= n)
            wr64(work + rec->hdr, vals[below(sizeof vals / sizeof *vals)]);
    } else if (si == 8) {
        unsigned sub = (unsigned)below(3);
        if (sub == 0 && seedm.nr) {
            Rec *rec = &seedm.r[below(seedm.nr)];
            size_t tl = strlen(rec->tag);
            if (rec->start + tl < n)
                work[rec->start + below(tl + 1)] = 0;
        } else if (sub == 1 && seedm.nr) {
            Rec *rec = &seedm.r[below(seedm.nr)], *o = &seedm.r[below(seedm.nr)];
            size_t tl = strlen(o->tag) + 1;
            if (rec->start + tl <= n) {
                memcpy(work + rec->start, o->tag, tl);
                if (below(2))
                    work[rec->start + tl - 1] = 'A';
            }
        } else if (seedm.nr > 1) {
            unsigned char *tmp = xalloc(seedlen);
            size_t i = below(seedm.nr), j = below(seedm.nr), at = 0;
            memcpy(tmp, seed, 8);
            at = 8;
            for (size_t k = 0; k < seedm.nr; k++) {
                Rec *rec = &seedm.r[k == i ? j : k == j ? i : k];
                size_t m = (size_t)(rec->off + rec->len - rec->start);
                memcpy(tmp + at, seed + rec->start, m);
                at += m;
            }
            memcpy(work, tmp, at);
            n = at;
            free(tmp);
        }
    } else if (si == 9) {
        if (below(2)) {
            Rec *rec = &seedm.r[below(seedm.nr)];
            n = insert_bytes(work, n, n, seed + rec->start, (size_t)(rec->off + rec->len - rec->start));
        } else {
            size_t m = 1 + below(512);
            unsigned char junk[512];
            for (size_t i = 0; i < m; i++)
                junk[i] = (unsigned char)rng();
            n = insert_bytes(work, n, n, junk, m);
        }
    } else {
        n = below(8193);
        for (size_t i = 0; i < n; i++)
            work[i] = (unsigned char)rng();
        if (n >= 8 && below(2))
            memcpy(work, "SFSNAP1\n", 8);
    }
    if (below(4) == 0)
        flip(work, n, 1 + below(3));
    return n;
}

static void run_case(const unsigned char *p, size_t n, const char *name) {
    cur = name;
    write_work(p, n);
    check(p, n);
    iters++;
}

static void make_seed(void) {
    memset(tag63, 't', 63);
    tag63[63] = 0;
    memset(taglong, 'x', 100);
    taglong[100] = 0;
    const char *td = getenv("TMPDIR");
    if (!td || !*td)
        td = "/tmp";
    size_t pl = strlen(td) + strlen("/fuzz_snapXXXXXX") + 1;
    path = xalloc(pl);
    snprintf(path, pl, "%s/fuzz_snapXXXXXX", td);
    int fd = mkstemp(path);
    if (fd < 0)
        failf("mkstemp %s: %s", path, strerror(errno));
    close(fd);
    unsigned char x[16], pit[64], ram[4096], d7[7] = {1, 2, 3, 4, 5, 6, 7};
    for (size_t i = 0; i < sizeof x; i++)
        x[i] = (unsigned char)(i * 37 + 11);
    for (size_t i = 0; i < sizeof pit; i++)
        pit[i] = (unsigned char)i;
    for (size_t i = 0; i < sizeof ram; i++)
        ram[i] = (unsigned char)(i ^ (i >> 8) ^ 0x5a);
    Snap *s = snap_create(path);
    if (!s)
        failf("snap_create for seed failed");
    snap_put(s, "a", "\x7f", 1);
    snap_put(s, "dev.x", x, sizeof x);
    snap_put(s, "pc.pit", pit, sizeof pit);
    snap_put(s, "ram", ram, sizeof ram);
    snap_put(s, "empty", "", 0);
    snap_put(s, tag63, d7, sizeof d7);
    if (snap_close(s))
        failf("snap_close for seed failed");
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        failf("reopen seed: %s", strerror(errno));
    off_t end = lseek(fd, 0, SEEK_END);
    if (end <= 0 || lseek(fd, 0, SEEK_SET) < 0)
        failf("seek seed failed");
    seedlen = (size_t)end;
    seed = xalloc(seedlen);
    for (size_t off = 0; off < seedlen;) {
        ssize_t k = read(fd, seed + off, seedlen - off);
        if (k <= 0)
            failf("read seed: %s", strerror(errno));
        off += (size_t)k;
    }
    close(fd);
    if (!model_parse(seed, seedlen, &seedm) || seedm.nr < 6)
        failf("model rejects the seed file the writer just made");
    for (size_t i = 0; i <= 8; i++)
        addhot(i);
    for (size_t i = 0; i < seedm.nr; i++) {
        Rec *r = &seedm.r[i];
        for (size_t off = (size_t)r->start; off <= (size_t)r->hdr + 8; off++)
            addhot(off);
        if (r->start)
            addhot((size_t)r->start - 1);
        addhot((size_t)r->off);
        addhot((size_t)(r->off + r->len));
        if (r->off + r->len > 0)
            addhot((size_t)(r->off + r->len - 1));
    }
    addhot(seedlen - 1);
    addhot(seedlen);
}

static void systematic(void) {
    for (size_t n = 0; n <= seedlen; n++)
        run_case(seed, n, "truncate-all");
    for (size_t i = 0; i < nhot; i++) {
        size_t off = hot[i];
        int dup = 0;
        for (size_t j = 0; j < i; j++)
            if (hot[j] == off)
                dup = 1;
        if (dup || off >= seedlen)
            continue;
        static const unsigned char vals[] = {0x00, 0xff, 'A', 0x80};
        for (size_t v = 0; v < sizeof vals; v++) {
            if (seed[off] == vals[v])
                continue;
            memcpy(work, seed, seedlen);
            work[off] = vals[v];
            run_case(work, seedlen, "header-flip");
        }
    }
    uint64_t specials[] = {0, 1, 8, ~(uint64_t)0, ~(uint64_t)0 - 7, 1ull << 63, seedlen, seedlen + 1};
    for (size_t i = 0; i < seedm.nr; i++) {
        Rec *rec = &seedm.r[i];
        uint64_t left = seedlen - (rec->hdr + 8);
        uint64_t all[10];
        memcpy(all, specials, sizeof specials);
        all[8] = left > 0 ? left - 1 : 0;
        all[9] = left + 1;
        for (size_t v = 0; v < sizeof all / sizeof *all; v++) {
            memcpy(work, seed, seedlen);
            wr64(work + rec->hdr, all[v]);
            run_case(work, seedlen, "length-extreme");
        }
        size_t m = (size_t)(rec->off + rec->len - rec->start);
        memcpy(work, seed, seedlen);
        size_t n = insert_bytes(work, seedlen, seedlen, seed + rec->start, m);
        run_case(work, n, "dup-record-end");
        memcpy(work, seed, seedlen);
        n = insert_bytes(work, seedlen, 8, seed + rec->start, m);
        run_case(work, n, "dup-record-start");
    }
    Rec *small = &seedm.r[0];
    size_t seg = (size_t)(small->off + small->len - small->start), reps = 50000;
    unsigned char *big = xalloc(seedlen + reps * seg);
    memcpy(big, seed, seedlen);
    for (size_t i = 0; i < reps; i++)
        memcpy(big + seedlen + i * seg, seed + small->start, seg);
    cur = "many-records";
    write_work(big, seedlen + reps * seg);
    if (!model_parse(big, seedlen + reps * seg, &curm))
        failf("model rejects many-record file");
    Snap *s = snap_open(path);
    if (!s)
        failf("snap_open rejects many-record file");
    Rec *e = model_find(&curm, "ram");
    if (!e || snap_size(s, "ram") != (size_t)e->len || snap_size(s, "absent.zz"))
        failf("many-record file: wrong sizes");
    unsigned char b[16];
    if (!snap_get(s, "a", b, 1) || b[0] != 0x7f)
        failf("many-record file: wrong first record");
    if (snap_close(s))
        failf("many-record file: snap_close failed");
    iters++;
    free(big);
}

static double elapsed_since(const struct timespec *t0) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - t0->tv_sec) + (double)(now.tv_nsec - t0->tv_nsec) / 1e9;
}

int main(int argc, char **argv) {
    double secs = 10;
    unsigned long long seedv = 1;
    if (argc > 3) {
        fprintf(stderr, "usage: %s [seconds [seed]]  (seconds 0 = 20000 random cases after the systematic sweep)\n", argv[0]);
        return 2;
    }
    if (argc > 1) {
        char *endp;
        secs = strtod(argv[1], &endp);
        if (endp == argv[1] || *endp || !(secs >= 0) || secs > 3600) {
            fprintf(stderr, "usage: %s [seconds [seed]]  (seconds 0 = 20000 random cases after the systematic sweep)\n", argv[0]);
            return 2;
        }
    }
    if (argc > 2) {
        char *endp;
        errno = 0;
        seedv = strtoull(argv[2], &endp, 0);
        if (errno || endp == argv[2] || *endp) {
            fprintf(stderr, "usage: %s [seconds [seed]]  (seconds 0 = 20000 random cases after the systematic sweep)\n", argv[0]);
            return 2;
        }
    }
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    rngstate = (uint64_t)seedv + 0x9e3779b97f4a7c15ull;
    printf("fuzz_snap: seed %llu, %s\n", seedv, secs == 0 ? "20000 random cases after systematic sweep" : "timed run");
    fflush(stdout);
    make_seed();
    work = xalloc(WORKCAP);
    systematic();
    for (unsigned long long done = 0;; done++) {
        if (secs == 0) {
            if (done >= 20000)
                break;
        } else if (done >= 1000 && (done & 63) == 0 && elapsed_since(&t0) >= secs)
            break;
        memcpy(work, seed, seedlen);
        size_t n = mutate(seedlen);
        write_work(work, n);
        check(work, n);
        iters++;
    }
    double el = elapsed_since(&t0);
    unlink(path);
    free(seedm.r), free(curm.r), free(hot), free(seed), free(work), free(path);
    printf("FUZZ_SNAP OK iterations=%llu seed=%llu seconds=%.3f\n", iters, seedv, el);
    return 0;
}
