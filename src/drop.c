// SPDX-License-Identifier: GPL-3.0-only
#include <dispatch/dispatch.h>
#include "drop.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char *join(const char *a, const char *b) {
    int n = strlen(a), slash = n && a[n - 1] != '/';
    char *p = malloc(n + slash + strlen(b) + 1);
    if (!p)
        return 0;
    memcpy(p, a, n);
    if (slash)
        p[n++] = '/';
    strcpy(p + n, b);
    return p;
}
static int exists(const char *p) {
    struct stat st;
    return lstat(p, &st) == 0;
}
static char *base_of(const char *path) { // the last component, trailing slashes off
    char *copy = strdup(path);
    if (!copy)
        return 0;
    int n = strlen(copy);
    while (n > 1 && copy[n - 1] == '/')
        copy[--n] = 0;
    char *slash = strrchr(copy, '/');
    char *r = strdup(slash ? slash + 1 : copy);
    free(copy);
    return r;
}
static int utf8_len(const char *s, int want) { // at most want bytes, never splitting a sequence
    if ((int)strlen(s) <= want)
        return (int)strlen(s);
    while (want > 0 && (s[want] & 0xc0) == 0x80)
        want--;
    return want;
}
static char *unique(const char *dir, const char *base) { // a name in dir that is not taken
    char *p = join(dir, base);
    if (!p)
        return 0;
    if (!exists(p))
        return p;
    free(p);
    const char *dot = 0;
    for (const char *s = base; *s; s++)
        if (*s == '.')
            dot = s;
    int stem = dot && dot > base ? (int)(dot - base) : (int)strlen(base);
    const char *ext = dot && dot > base ? dot : "";
    for (int k = 2; k < 10000; k++) {
        char num[16];
        int nl = snprintf(num, sizeof num, " %d", k);
        int el = utf8_len(ext, 255 - nl);
        int sl = utf8_len(base, stem < 255 - nl - el ? stem : 255 - nl - el);
        int cap = strlen(dir) + 1 + sl + nl + el + 1;
        p = malloc(cap);
        if (!p)
            return 0;
        snprintf(p, cap, "%s/%.*s%s%.*s", dir, sl, base, num, el, ext);
        if (!exists(p))
            return p;
        free(p), p = 0;
    }
    return 0;
}
static int write_span(int out, const char *buf, size_t n) {
    while (n) {
        ssize_t w = write(out, buf, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return 0;
        buf += w, n -= w;
    }
    return 1;
}
static int copy_span(int in, int out, off_t from, off_t to, char *buf, size_t bs) {
    if (lseek(in, from, SEEK_SET) != from || lseek(out, from, SEEK_SET) != from)
        return 0;
    while (from < to) {
        size_t want = to - from < (off_t)bs ? (size_t)(to - from) : bs;
        ssize_t r = read(in, buf, want);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0 || !write_span(out, buf, r))
            return 0;
        from += r;
    }
    return 1;
}
static int copy_file(const char *src, const char *dst, int mode) {
    int in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0)
        return 0;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (out < 0) {
        close(in);
        return 0;
    }
    char buf[65536];
    struct stat st;
    int ok = !fstat(in, &st) && S_ISREG(st.st_mode);
    off_t end = ok ? st.st_size : 0, pos = 0;
    int sparse = ok;
    if (sparse) {
        errno = 0;
        off_t d = lseek(in, 0, SEEK_DATA);
        if (d < 0 && errno != ENXIO)
            sparse = 0; // no hole reporting here: plain copy below
        if (sparse) {
            while (pos < end) {
                d = lseek(in, pos, SEEK_DATA);
                if (d < 0) {
                    if (errno == ENXIO)
                        break;
                    ok = 0;
                    break;
                }
                if (d > end)
                    d = end;
                if (d < pos) {
                    ok = 0;
                    break;
                }
                off_t h = lseek(in, d, SEEK_HOLE);
                if (h < 0 || h < d) {
                    ok = 0;
                    break;
                }
                if (h > end)
                    h = end;
                if (!copy_span(in, out, d, h, buf, sizeof buf)) {
                    ok = 0;
                    break;
                }
                pos = h;
            }
            if (ok && ftruncate(out, end))
                ok = 0;
        }
    }
    if (ok && !sparse) {
        if (lseek(in, 0, SEEK_SET))
            ok = 0;
        while (ok) {
            ssize_t r = read(in, buf, sizeof buf);
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0) {
                ok = 0;
                break;
            }
            if (!r)
                break;
            ok = write_span(out, buf, r);
        }
    }
    int c1 = close(in), c2 = close(out);
    if (!ok || c1 || c2)
        ok = 0;
    if (!ok)
        unlink(dst);
    return ok;
}
static void remove_tree(const char *p) {
    struct stat st;
    if (lstat(p, &st))
        return;
    if (S_ISDIR(st.st_mode)) {
        chmod(p, 0700); // staged folders can be read-only
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
                    char *c = join(p, e->d_name);
                    if (c)
                        remove_tree(c), free(c);
                }
            closedir(d);
        }
        rmdir(p);
    } else
        unlink(p);
}
static int copy_any(const char *src, const char *dst, int depth) {
    struct stat st;
    if (depth > 32 || lstat(src, &st))
        return 0;
    if (S_ISDIR(st.st_mode) && drop_root()) {
        struct stat stage;
        if (!stat(drop_root(), &stage) && stage.st_dev == st.st_dev && stage.st_ino == st.st_ino)
            return depth != 0; // never stage our own output when a parent is dropped
    }
    if (S_ISLNK(st.st_mode))
        return 1; // skipped: a dropped symlink never pulls in files outside the dropped tree
    if (S_ISREG(st.st_mode))
        return copy_file(src, dst, st.st_mode & 0777);
    if (!S_ISDIR(st.st_mode))
        return 0;
    DIR *d = opendir(src);
    if (!d)
        return 0;
    char **names = 0; // listed before dst is made: dst may sit inside src
    int n = 0, cap = 0, bad = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            if (n == cap) {
                int nc = cap ? cap * 2 : 16;
                char **np = realloc(names, (size_t)nc * sizeof *names);
                if (!np)
                    bad = 1;
                else
                    names = np, cap = nc;
            }
            if (!bad && !(names[n] = strdup(e->d_name)))
                bad = 1;
            if (!bad)
                n++;
        }
    closedir(d);
    int made = !mkdir(dst, (st.st_mode & 0777) | 0700); // writable while filling, even for a read-only folder
    int ok = !bad && (made || errno == EEXIST);
    for (int i = 0; ok && i < n; i++) {
        char *s = join(src, names[i]), *t = join(dst, names[i]);
        if (!s || !t || !copy_any(s, t, depth + 1))
            ok = 0;
        free(s), free(t);
    }
    if (ok && made)
        chmod(dst, st.st_mode & 0777);
    for (int i = 0; i < n; i++)
        free(names[i]);
    free(names);
    return ok;
}
char *drop_copy(const char *dir, const char *const *paths, int n) {
    if (!dir || !*dir || !paths || n <= 0)
        return 0;
    pthread_mutex_lock(&mu);
    char *list = 0;
    size_t len = 0, cap = 0;
    int bad = 0;
    for (int i = 0; !bad && i < n; i++) {
        if (!paths[i] || !*paths[i])
            continue;
        char *norm = strdup(paths[i]);
        if (!norm) {
            bad = 1;
            break;
        }
        int nn = strlen(norm);
        while (nn > 1 && norm[nn - 1] == '/')
            norm[--nn] = 0;
        const char *src = norm;
        if (!*src) {
            free(norm);
            continue;
        }
        char *base = base_of(src);
        if (!base || !*base || !strcmp(base, ".") || !strcmp(base, "..") || strchr(base, '\n') || strchr(base, '\r')) {
            free(base), free(norm); // a newline would split the guest's list into bogus names
            continue;
        }
        struct stat st;
        if (!lstat(src, &st) && S_ISLNK(st.st_mode)) {
            fprintf(stderr, "drop: skipped a link: %s\n", src);
            free(base), free(norm);
            continue;
        }
        char *dst = unique(dir, base);
        free(base);
        if (!dst || !copy_any(src, dst, 0)) {
            fprintf(stderr, "drop: cannot copy %s: %s\n", src, strerror(errno)); // e.g. macOS refusing Desktop/Downloads access
            if (dst)
                remove_tree(dst), free(dst); // a half copy is no copy
            free(norm);
            continue;
        }
        free(norm);
        char *entry = base_of(dst);
        free(dst);
        if (!entry) {
            bad = 1;
            break;
        }
        size_t el = strlen(entry);
        if (len + el + 2 > cap) {
            size_t nc = (len + el + 2) * 2;
            char *np = realloc(list, nc);
            if (!np)
                bad = 1;
            else
                list = np, cap = nc;
        }
        if (!bad) {
            if (len)
                list[len++] = '\n';
            memcpy(list + len, entry, el);
            list[len += el] = 0;
        }
        free(entry);
    }

    pthread_mutex_unlock(&mu);
    if (bad || !len) {
        free(list);
        return 0;
    }
    return list;
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static char *root;
static void cleanup(void) {
    pthread_mutex_lock(&mu);
    if (root) remove_tree(root);
    pthread_mutex_unlock(&mu);
}
static void init_root(void) {
    const char *tmp = getenv("TMPDIR");
    root = join(tmp && *tmp ? tmp : "/tmp", "sfstage.XXXXXX");
    if (!root || !mkdtemp(root)) {
        free(root);
        root = NULL;
        return;
    }
    char *dir = join(root, "_drop");
    if (!dir || mkdir(dir, 0700) || atexit(cleanup)) {
        remove_tree(root);
        free(root);
        root = NULL;
    }
    free(dir);
    if (root) {
        dir = join(root, "_out");
        if (!dir || mkdir(dir, 0700)) {
            remove_tree(root);
            free(root);
            root = NULL;
        }
        free(dir);
    }
}
int drop_off(void) {
    const char *v = getenv("SF_DROP");
    return v && !strcmp(v, "0");
}
const char *drop_root(void) {
    const char *clip = getenv("SF_CLIPBOARD");
    if (drop_off() && clip && !strcmp(clip, "0")) return NULL;
    pthread_once(&once, init_root);
    return root;
}
static int put_image(const char *dir, const char *name, const void *data, size_t n) {
    char *path = join(dir, name);
    FILE *f = path ? fopen(path, "wb") : NULL;
    free(path);
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    return !fclose(f) && ok;
}
static char *stage(const char *const *paths, int n, const void *png, size_t pn, const void *bmp, size_t bn) { // copied beside _drop/, then moved in whole: Windows never sees half a batch
    char *dir = drop_root() ? join(root, "_drop/bXXXXXX") : NULL, *tmp = drop_root() ? join(root, "sXXXXXX") : NULL;
    if (!dir || !tmp || !mkdtemp(tmp) || (!mkdtemp(dir) && (rmdir(tmp), 1))) {
        free(dir), free(tmp);
        return NULL;
    }
    char *names = NULL, *list = NULL;
    if (paths)
        names = drop_copy(tmp, paths, n);
    else if (put_image(tmp, "image.png", png, pn) && put_image(tmp, "image.bmp", bmp, bn))
        names = strdup("image.png");
    if (names && (rename(tmp, dir) || asprintf(&list, "%s\n%s", strrchr(dir, '/') + 1, names) < 0))
        list = NULL;
    if (!list) {
        pthread_mutex_lock(&mu);
        remove_tree(tmp), remove_tree(dir);
        pthread_mutex_unlock(&mu);
    }
    free(names), free(dir), free(tmp);
    return list;
}
static int out_id(const char *id) { return id && strlen(id) == 8 && strspn(id, "0123456789abcdef") == 8; }
static struct { char id[9]; int writers; } active[64]; // under mu: WebDAV requests in flight into _out/<id>
static char gone[256][9];                              // under mu: claimed or discarded batches, newest replacing oldest
static unsigned gone_next;
static int is_gone(const char *id) {
    for (int i = 0; i < 256; i++)
        if (!strcmp(gone[i], id)) return 1;
    return 0;
}
static void mark_gone(const char *id) {
    if (!is_gone(id)) memcpy(gone[gone_next++ % 256], id, 9);
}
static int writers(const char *id) {
    for (int i = 0; i < 64; i++)
        if (active[i].writers && !strcmp(active[i].id, id)) return active[i].writers;
    return 0;
}
int drop_out_begin(const char *id) {
    if (!out_id(id) || drop_off()) return 0; // SF_DROP=0 keeps the share for image paste only: no uploads
    pthread_mutex_lock(&mu);
    int ok = 0, slot = -1;
    if (!is_gone(id)) {
        for (int i = 0; i < 64; i++) {
            if (active[i].writers && !strcmp(active[i].id, id)) { slot = i; break; }
            if (!active[i].writers && slot < 0) slot = i;
        }
        if (slot >= 0) {
            memcpy(active[slot].id, id, 9);
            active[slot].writers++, ok = 1;
        }
    }
    pthread_mutex_unlock(&mu);
    return ok;
}
static void remove_later(void *p);
void drop_out_end(const char *id) {
    pthread_mutex_lock(&mu);
    char *left = NULL;
    for (int i = 0; i < 64; i++)
        if (active[i].writers && !strcmp(active[i].id, id)) {
            if (!--active[i].writers && is_gone(id) && root) { // discarded while this wrote: remove what it left
                char *out = join(root, "_out");
                left = out ? join(out, id) : NULL;
                free(out);
            }
            break;
        }
    pthread_mutex_unlock(&mu);
    if (left) dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), left, remove_later);
}
static void remove_later(void *p) { // recursive deletes stay off the main thread and out of everyone's way
    pthread_mutex_lock(&mu);
    remove_tree(p);
    pthread_mutex_unlock(&mu);
    free(p);
}
static void discard(const char *id, int owned) {
    if (!out_id(id) || !drop_root()) return;
    char *out = join(root, "_out"), *from = out ? join(out, id) : NULL, *to = owned ? join(root, id) : NULL;
    pthread_mutex_lock(&mu);
    mark_gone(id); // no more writes from now: a writer still inside removes _out/<id> itself when it ends
    int busy = writers(id);
    pthread_mutex_unlock(&mu);
    if (from && !busy) dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), from, remove_later), from = NULL;
    if (to) dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), to, remove_later), to = NULL;
    free(out), free(from);
}
void drop_discard(const char *id) { discard(id, 1); }
void drop_discard_out(const char *id) { discard(id, 0); }
int drop_claim(const char *id) {
    if (!out_id(id) || !drop_root()) return 0;
    char *out = join(root, "_out"), *from = out ? join(out, id) : NULL, *to = join(root, id);
    struct stat st;
    pthread_mutex_lock(&mu);
    int ok = from && to && !is_gone(id) && !writers(id) && !lstat(from, &st) && S_ISDIR(st.st_mode) && !renamex_np(from, to, RENAME_EXCL);
    if (ok) mark_gone(id); // nothing more goes into _out/<id>: a MKCOL could otherwise make it again
    pthread_mutex_unlock(&mu);
    free(out), free(from), free(to);
    return ok;
}
char *drop_stage(const char *const *paths, int n) {
    return !paths || drop_off() ? NULL : stage(paths, n, NULL, 0, NULL, 0);
}
char *drop_image(const void *png, size_t pn, const void *bmp, size_t bn) {
    return png && pn && bmp && bn ? stage(NULL, 0, png, pn, bmp, bn) : NULL;
}
void drop_done(const char *id) {
    if (strlen(id) != 7 || *id != 'b' ||
        strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 7 || !drop_root())
        return;
    char *dir = NULL;
    if (asprintf(&dir, "%s/_drop/%s", root, id) < 0)
        return;
    pthread_mutex_lock(&mu);
    remove_tree(dir);
    pthread_mutex_unlock(&mu);
    free(dir);
}
