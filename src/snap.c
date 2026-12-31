// SPDX-License-Identifier: GPL-3.0-only
#include "snap.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct { char tag[64]; uint64_t off, len; } Rec;
struct Snap {
    int fd, saving, bad;
    char *path, *tmp;
    Rec *r;
    size_t nr, cap;
};
static const char magic[] = "SFSNAP1\n";
static int wr(Snap *s, const void *p, size_t n) {
    for (const char *c = p; n;) {
        ssize_t k = write(s->fd, c, n);
        if (k <= 0) {
            __atomic_store_n(&s->bad, 1, __ATOMIC_RELAXED);
            return 0;
        }
        c += k, n -= (size_t)k;
    }
    return 1;
}
unsigned long long snap_clock;
Snap *snap_create(const char *path) {
    Snap *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    if (asprintf(&s->tmp, "%s.part.XXXXXX", path) < 0)
        return free(s), NULL;
    if (!(s->path = strdup(path)))
        return free(s->tmp), free(s), NULL;
    s->saving = 1;
    s->fd = mkostemp(s->tmp, O_CLOEXEC);
    if (s->fd < 0 || !wr(s, magic, 8)) {
        if (s->fd >= 0)
            close(s->fd), unlink(s->tmp);
        free(s->tmp), free(s->path), free(s);
        return NULL;
    }
    return s;
}
void snap_put(Snap *s, const char *tag, const void *p, size_t n) {
    size_t tl = strlen(tag);
    if (!s || __atomic_load_n(&s->bad, __ATOMIC_RELAXED) || !s->saving) return;
    if (tl > 63) { __atomic_store_n(&s->bad, 1, __ATOMIC_RELAXED); return; }
    uint64_t len = n;
    wr(s, tag, tl + 1), wr(s, &len, 8), wr(s, p, n);
}
Snap *snap_open(const char *path) {
    Snap *s = calloc(1, sizeof *s);
    char m[8];
    if (!s)
        return NULL;
    s->fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    if (s->fd < 0 || fstat(s->fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 8 || pread(s->fd, m, 8, 0) != 8 || memcmp(m, magic, 8))
        goto fail;
    uint64_t end = st.st_size;
    for (uint64_t at = 8; at < (uint64_t)end;) {
        char t[64];
        ssize_t k = pread(s->fd, t, 64, (off_t)at);
        size_t tl = k > 0 ? strnlen(t, (size_t)k) : 64;
        uint64_t len, hdr = at + tl + 1;
        if (tl >= 64 || tl == (size_t)k || end - at < tl + 9 || pread(s->fd, &len, 8, (off_t)hdr) != 8 || len > end - (hdr + 8))
            goto fail;
        if (s->nr == s->cap) {
            size_t nc = s->cap ? 2 * s->cap : 64;
            Rec *r;
            if (nc < s->cap || nc > SIZE_MAX / sizeof *r)
                goto fail;
            r = realloc(s->r, nc * sizeof *r);
            if (!r)
                goto fail;
            s->r = r, s->cap = nc;
        }
        memset(&s->r[s->nr], 0, sizeof s->r[s->nr]);
        memcpy(s->r[s->nr].tag, t, tl + 1);
        s->r[s->nr].off = hdr + 8, s->r[s->nr].len = len, s->nr++;
        at = hdr + 8 + len;
    }
    return s;
fail:
    if (s->fd >= 0)
        close(s->fd);
    free(s->r), free(s);
    return NULL;
}
static Rec *find(Snap *s, const char *tag) {
    for (size_t i = 0; s && !s->saving && i < s->nr; i++)
        if (!strcmp(s->r[i].tag, tag))
            return &s->r[i];
    return NULL;
}
size_t snap_size(Snap *s, const char *tag) {
    Rec *r = find(s, tag);
    return r ? r->len : 0;
}
void snap_list(Snap *s, void (*cb)(const char *tag, size_t len, void *ctx), void *ctx) {
    for (size_t i = 0; cb && s && !s->saving && i < s->nr; i++)
        cb(s->r[i].tag, s->r[i].len, ctx);
}
static int read_rec(Snap *s, Rec *r, size_t off, void *p, size_t n) {
    if (!r || off > r->len || n > r->len - off)
        return 0;
    for (char *c = p; n;) {
        ssize_t k = pread(s->fd, c, n, (off_t)(r->off + off));
        if (k <= 0) {
            __atomic_store_n(&s->bad, 1, __ATOMIC_RELAXED);
            return 0;
        }
        c += k, n -= (size_t)k, off += (size_t)k;
    }
    return 1;
}

int snap_read(Snap *s, const char *tag, size_t off, void *p, size_t n) {
    return read_rec(s, find(s, tag), off, p, n);
}
int snap_get(Snap *s, const char *tag, void *p, size_t n) {
    Rec *r = find(s, tag);
    return r && r->len == n && read_rec(s, r, 0, p, n);
}
int snap_close(Snap *s) {
    if (!s)
        return -1;
    int bad = __atomic_load_n(&s->bad, __ATOMIC_RELAXED);
    if (s->saving) {
        if (!bad && fcntl(s->fd, F_FULLFSYNC) && fsync(s->fd))
            bad = 1;
        if (close(s->fd) || bad || rename(s->tmp, s->path))
            bad = 1, unlink(s->tmp);
    } else
        close(s->fd);
    free(s->tmp), free(s->path), free(s->r), free(s);
    return bad ? -1 : 0;
}
void snap_fail(Snap *s) { __atomic_store_n(&s->bad, 1, __ATOMIC_RELAXED); }
