// SPDX-License-Identifier: GPL-3.0-only
// WebDAV for an optional shared Mac folder and read-only drop staging.
#include "dav.h"
#include "drop.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif
#ifndef NAME_MAX
#define NAME_MAX 255
#endif
#define DAV_PATH PATH_MAX
#define BODY_LIMIT (4 << 20)
#define BUF_LIMIT (8 << 20)
#define COPY_DEPTH 64
#define RM_DEPTH 64 // one open directory per level: stay far below the 256 descriptors macOS allows
#define IO_CHUNK (1 << 20) // stream file bodies in 1 MiB pieces instead of buffering the whole file

typedef unsigned char u8;
typedef struct { char *p; size_t n, cap; int bad, stream; FILE *spill; } Buf;
typedef struct { int fd; u8 buf[16384]; int off, len, keep, minor; char out[9]; } Conn; // out: the _out batch being written to
typedef struct { char parent[PATH_MAX]; char leaf[NAME_MAX + 1]; int isroot; } Loc;
// vname is the virtual folder name in a multi-share root ("" for a single share or _drop).
typedef DavShare Root;
static pthread_mutex_t shares_mu = PTHREAD_MUTEX_INITIALIZER;
static char *shares_spec;
static unsigned long long shares_gen = 1;

int dav_shares_set(const char *spec) {
    char *copy = strdup(spec ? spec : "");
    if (!copy) return 0;
    pthread_mutex_lock(&shares_mu);
    free(shares_spec);
    shares_spec = copy;
    shares_gen++;
    pthread_mutex_unlock(&shares_mu);
    return 1;
}
static char *shares_snapshot(unsigned long long *gen) {
    pthread_mutex_lock(&shares_mu);
    if (gen && *gen == shares_gen) {
        pthread_mutex_unlock(&shares_mu);
        return NULL;
    }
    const char *spec = shares_spec ? shares_spec : getenv("SHARE");
    char *copy = strdup(spec ? spec : "");
    if (gen) *gen = copy ? shares_gen : 0;
    pthread_mutex_unlock(&shares_mu);
    return copy;
}
char *dav_shares_get(void) { return shares_snapshot(NULL); }
typedef struct { char ns[160]; char name[64]; } Prop;
typedef struct { Prop p[64]; int n, all, propname; } PropReq;
typedef struct {
    Conn *c;
    int chunked, expect, continued;
    long long left;
    int chunk, done, body_read;
} Body;
typedef struct {
    char method[32], target[8192], dest[8192], range[192], ifhdr[1024], ctype[128];
    char if_none[512], if_mod[128], if_match[512];
    int minor, keep, close_conn, keep_conn, depth, overwrite, has_dest, expect;
    int has_clen, chunked, body_read;
    long long clen;
} Req;

static int smaller(int a, int b) { return a < b ? a : b; }
static int isdir_mode(mode_t m) { return S_ISDIR(m); }
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int has_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return 1;
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return 1;
    return 0;
}

/* ---- output buffers ---- */
static void bneed(Buf *b, size_t k) {
    if (b->bad) return;
    if (k > BUF_LIMIT || b->n + k + 1 > BUF_LIMIT) { b->bad = 1; return; }
    if (b->n + k + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 1024;
    while (c < b->n + k + 1) c *= 2;
    char *q = realloc(b->p, c);
    if (!q) { b->bad = 1; return; }
    b->p = q, b->cap = c;
}
static void bput(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    // Generate the listing only once. A second directory walk can change
    // Content-Length underneath a persistent connection. Spill large listings.
    if (b->stream && b->n + n > 65536) {
        if (!b->spill) {
            b->spill = tmpfile();
            if (!b->spill || (b->n && fwrite(b->p, 1, b->n, b->spill) != b->n)) {
                b->bad = 1;
                return;
            }
        }
        if (fwrite(s, 1, n, b->spill) != n) b->bad = 1;
        b->n += n;
        return;
    }
    bneed(b, n);
    if (b->bad) return;
    memcpy(b->p + b->n, s, n), b->n += n, b->p[b->n] = 0;
}
static void bs(Buf *b, const char *s) { bput(b, s, strlen(s)); }
static void bprintf(Buf *b, const char *fmt, ...) {
    if (b->bad) return;
    char tmp[1024];
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int k = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (k < 0) { va_end(ap2); b->bad = 1; return; }
    if ((size_t)k < sizeof tmp) {
        va_end(ap2);
        bput(b, tmp, (size_t)k);
        return;
    }
    char *q = malloc((size_t)k + 1);
    if (!q) { va_end(ap2); b->bad = 1; return; }
    vsnprintf(q, (size_t)k + 1, fmt, ap2);
    va_end(ap2);
    bput(b, q, (size_t)k);
    free(q);
}
static void xml_esc(Buf *b, const char *s) {
    for (const u8 *p = (const u8 *)s; *p; p++) {
        if (*p == '&') bs(b, "&amp;");
        else if (*p == '<') bs(b, "&lt;");
        else if (*p == '>') bs(b, "&gt;");
        else if (*p == '"') bs(b, "&quot;");
        else if (*p == '\'') bs(b, "&apos;");
        else if (*p >= 0x20 || *p == '\t') bput(b, (const char *)p, 1);
    }
}

/* ---- socket and HTTP plumbing ---- */
static pthread_mutex_t pause_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pause_cv = PTHREAD_COND_INITIALIZER;
static int paused;
void dav_pause(int pause) {
    pthread_mutex_lock(&pause_mu);
    paused = pause;
    pthread_cond_broadcast(&pause_cv);
    pthread_mutex_unlock(&pause_mu);
}
static void dav_gate(void) {
    pthread_mutex_lock(&pause_mu);
    while (paused)
        pthread_cond_wait(&pause_cv, &pause_mu);
    pthread_mutex_unlock(&pause_mu);
}
static int send_all(int fd, const void *p, size_t n) {
    const u8 *b = p;
    while (n) {
        dav_gate();
        ssize_t w = send(fd, b, n, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (!w) return -1;
        b += w, n -= (size_t)w;
    }
    return 0;
}
static int fill(Conn *c) {
    dav_gate();
    if (c->off < c->len) return 1;
    c->off = c->len = 0;
    for (;;) {
        ssize_t n = read(c->fd, c->buf, sizeof c->buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (!n) return -1;
        c->len = (int)n;
        return 1;
    }
}
static int get_exact(Conn *c, void *p, int n) {
    u8 *b = p;
    int got = 0;
    while (got < n) {
        if (fill(c) < 0) return -1;
        int k = smaller(n - got, c->len - c->off);
        memcpy(b + got, c->buf + c->off, k);
        c->off += k, got += k;
    }
    return 0;
}
static int read_some(Conn *c, void *p, int max) {
    if (max <= 0) return 0;
    if (fill(c) < 0) return -1;
    int k = smaller(max, c->len - c->off);
    memcpy(p, c->buf + c->off, k);
    c->off += k;
    return k;
}
static int line(Conn *c, char *out, int max) {
    int n = 0;
    for (;;) {
        if (fill(c) < 0) return n ? -2 : -1;
        while (c->off < c->len) {
            int ch = c->buf[c->off++];
            if (ch == '\n') {
                if (n && out[n - 1] == '\r') n--;
                out[n] = 0;
                return n;
            }
            if (n + 1 >= max) return -2;
            out[n++] = (char)ch;
        }
    }
}
static const char *reason(int code) {
    switch (code) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 304: return "Not Modified";
    case 207: return "Multi-Status";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 412: return "Precondition Failed";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 416: return "Range Not Satisfiable";
    case 501: return "Not Implemented";
    case 507: return "Insufficient Storage";
    default: return "Internal Server Error";
    }
}
static void rfc1123(time_t t, char *out, size_t n) {
    static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *mo[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, n, "%s, %02d %s %04d %02d:%02d:%02d GMT", wd[tm.tm_wday % 7], tm.tm_mday,
             mo[tm.tm_mon % 12], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
}
static void iso8601(time_t t, char *out, size_t n) {
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}
static void etag_of(const struct stat *st, char *out, size_t n) {
    snprintf(out, n, "\"%llx-%llx-%llx.%lx\"", (unsigned long long)st->st_ino,
             (unsigned long long)st->st_size, (unsigned long long)st->st_mtime,
             (unsigned long)(st->st_mtimespec.tv_nsec / 1000));
}
static int etag_match(const char *h, const char *etag, int weak_ok) {
    while (*h) {
        while (*h == ' ' || *h == '\t' || *h == ',') h++;
        if (!*h) break;
        if (!strcmp(h, "*")) return 1;
        if (weak_ok && *h == 'W' && h[1] == '/') h += 2;
        const char *s = h;
        while (*h && *h != ',') h++;
        const char *e = h;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        size_t n = (size_t)(e - s), el = strlen(etag);
        if (n == el && !memcmp(s, etag, n)) return 1;
    }
    return 0;
}
static int http_date(const char *s, time_t *out) {
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    char *e = strptime(s, "%a, %d %b %Y %H:%M:%S GMT", &tm);
    if (!e || *e) return -1;
    *out = timegm(&tm);
    return 0;
}
// PUT and MKCOL answer last, and a guest may say that its batch is complete as soon as it has the answer: by then the
// writing must have ended, or drop_claim would refuse the batch.
static void out_done(Conn *c) {
    if (c->out[0]) drop_out_end(c->out), c->out[0] = 0;
}
static int send_head(Conn *c, int code, const char *extra, long long len) {
    out_done(c);
    char date[64], h[3072];
    rfc1123(time(0), date, sizeof date);
    int n = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nDate: %s\r\nServer: Superfast\r\nConnection: %s\r\n",
                     code, reason(code), date, c->keep ? "keep-alive" : "close");
    if (n < 0 || (size_t)n >= sizeof h) return -1;
    if (len >= 0) {
        n += snprintf(h + n, sizeof h - (size_t)n, "Content-Length: %lld\r\n", len);
        if (n < 0 || (size_t)n >= sizeof h) return -1;
    }
    if (extra && *extra) {
        n += snprintf(h + n, sizeof h - (size_t)n, "%s", extra);
        if (n < 0 || (size_t)n >= sizeof h) return -1;
    }
    if ((size_t)n + 2 > sizeof h) return -1;
    memcpy(h + n, "\r\n", 2), n += 2;
    return send_all(c->fd, h, (size_t)n);
}
static int has_body(const Req *r) { return r->chunked || r->clen > 0; }
static int respond(Conn *c, int code, const char *extra, const void *body, size_t len, int head) {
    if (send_head(c, code, extra, head ? (long long)len : (long long)len)) return -1;
    if (!head && len && send_all(c->fd, body, len)) return -1;
    return 0;
}
static int reply_empty(Conn *c, Req *req, int code, const char *extra) {
    if (has_body(req) && !req->body_read) c->keep = 0;
    if (send_head(c, code, extra, code == 204 ? -1 : 0)) return -1;
    return 0;
}
static int reply_body(Conn *c, Req *req, int code, const char *extra, const char *body, size_t len) {
    if (has_body(req) && !req->body_read) c->keep = 0;
    return respond(c, code, extra, body, len, 0);
}

/* ---- request bodies ---- */
static void body_init(Body *b, Conn *c, Req *req) {
    b->c = c, b->chunked = req->chunked, b->expect = req->expect, b->continued = 0;
    b->left = req->chunked ? 0 : req->clen;
    b->chunk = -1, b->done = req->chunked ? 0 : (req->clen <= 0);
    b->body_read = 0;
}
static int body_read(Body *b, void *dst, int max) {
    dav_gate(); // before the done test: a paused PUT must not reach its rename
    if (b->done) return 0;
    if (!b->continued && b->expect) {
        b->continued = 1;
        static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
        if (send_all(b->c->fd, cont, sizeof cont - 1)) return -1;
    }
    if (!b->chunked) {
        int want = max;
        if ((long long)want > b->left) want = (int)b->left;
        int n = read_some(b->c, dst, want);
        if (n <= 0) return -1;
        b->left -= n;
        if (!b->left) b->done = 1;
        return n;
    }
    for (;;) {
        if (b->chunk > 0) {
            int want = smaller(max, b->chunk);
            int n = read_some(b->c, dst, want);
            if (n <= 0) return -1;
            b->chunk -= n;
            if (!b->chunk) {
                char crlf[2];
                if (get_exact(b->c, crlf, 2) || crlf[0] != '\r' || crlf[1] != '\n') return -1;
            }
            return n;
        }
        char ln[256];
        int m = line(b->c, ln, sizeof ln);
        if (m < 0) return -1;
        char *end = 0;
        errno = 0;
        unsigned long sz = strtoul(ln, &end, 16);
        if (end == ln || errno || sz > 0x7ffffffful || (*end && *end != ';' && !isspace((u8)*end))) return -1;
        if (!sz) {
            for (;;) {
                char tr[1024];
                int k = line(b->c, tr, sizeof tr);
                if (k < 0) return -1;
                if (!k) break;
            }
            b->done = 1;
            return 0;
        }
        b->chunk = (int)sz;
    }
}
static int read_small(Conn *c, Req *req, int limit, char **out, int *outlen) {
    Body b;
    body_init(&b, c, req);
    int cap = 1024, n = 0;
    char *buf = malloc((size_t)cap + 1); // +1: always NUL-terminated for the callers
    if (!buf) return 500;
    for (;;) {
        if (n == cap) {
            if (cap >= limit) { free(buf); return 413; }
            int nc = cap * 2;
            if (nc > limit) nc = limit;
            char *q = realloc(buf, (size_t)nc + 1);
            if (!q) { free(buf); return 500; }
            buf = q, cap = nc;
        }
        int k = body_read(&b, buf + n, cap - n);
        if (k < 0) { free(buf); return 400; }
        if (!k) break;
        n += k;
        buf[n] = 0;
    }
    buf[n] = 0;
    if (b.done) req->body_read = 1;
    *out = buf, *outlen = n;
    return 0;
}
static int discard_body(Conn *c, Req *req) {
    Body b;
    body_init(&b, c, req);
    char tmp[4096];
    for (;;) {
        int k = body_read(&b, tmp, sizeof tmp);
        if (k < 0) return -1;
        if (!k) break;
    }
    req->body_read = 1;
    return 0;
}

/* ---- paths and filesystem ---- */
typedef struct { char buf[DAV_PATH]; char *part[256]; int n, alias; } Path;
// Windows XP can open and change files in a server's root but not make new ones there, so its guest tools use /_mac/...
// instead: another name for the root, and answers to such a request use it as well.
static _Thread_local int aliased; // the request being answered came that way
static int parse_path(const char *raw, Path *p) {
    memset(p, 0, sizeof *p);
    const char *s = raw;
    if (!strncasecmp(s, "http://", 7) || !strncasecmp(s, "https://", 8)) {
        const char *h = s + (s[4] == 's' || s[4] == 'S' ? 8 : 7);
        const char *slash = strchr(h, '/');
        s = slash ? slash : "/";
    }
    const char *q = strchr(s, '?');
    size_t len = q ? (size_t)(q - s) : strlen(s);
    if (!len || s[0] != '/') return 400;
    int n = 0, pos = 0;
    size_t i = 0;
    while (i < len) {
        while (i < len && s[i] == '/') i++;
        if (i >= len) break;
        size_t start = i;
        while (i < len && s[i] != '/') i++;
        if (n >= (int)(sizeof p->part / sizeof p->part[0])) return 403;
        if (pos >= DAV_PATH - 1) return 400;
        char *seg = p->buf + pos;
        p->part[n++] = seg;
        for (size_t j = start; j < i; j++) {
            int ch = (u8)s[j];
            if (ch == '%') {
                if (j + 2 >= i || hexval((u8)s[j + 1]) < 0 || hexval((u8)s[j + 2]) < 0) return 400;
                ch = hexval((u8)s[j + 1]) << 4 | hexval((u8)s[j + 2]);
                j += 2;
            }
            if (!ch || ch == '/') return 403;
            if (pos >= DAV_PATH - 1) return 400;
            p->buf[pos++] = (char)ch;
        }
        if (pos >= DAV_PATH - 1) return 400;
        p->buf[pos++] = 0;
        if (!strcmp(seg, ".") || !strcmp(seg, "..")) return 403;
    }
    p->n = n;
    if (n && !strcasecmp(p->part[0], "_mac"))
        p->alias = 1, memmove(p->part, p->part + 1, --p->n * sizeof *p->part);
    return 0;
}
static void path_tail(Path *p, int first, Path *o) { // the segments from first on, still pointing into p
    memset(o, 0, sizeof *o);
    for (int i = first; i < p->n; i++)
        o->part[o->n++] = p->part[i];
}
static int inside_root(const char *root, const char *p) {
    size_t n = strlen(root);
    while (n > 1 && root[n - 1] == '/') n--;
    if (n == 1 && root[0] == '/') return 1;
    return !strncmp(p, root, n) && (p[n] == 0 || p[n] == '/');
}
static int fsstatus(int e) {
    switch (e) {
    case ENOENT: case ENOTDIR: return 404;
    case EACCES: case EPERM: case EROFS: return 403;
    case ENOSPC: case EDQUOT: return 507;
    case EEXIST: return 405;
    case ENAMETOOLONG: return 400;
    case EINVAL: case ELOOP: return 403;
    case ENOTEMPTY: return 409;
    default: return 500;
    }
}
static int resolve_parent(Root *r, Path *p, Loc *l) {
    char cur[PATH_MAX];
    if (strlen(r->root) >= sizeof cur) { errno = ENAMETOOLONG; return -1; }
    strcpy(cur, r->root);
    for (int i = 0; i + 1 < p->n; i++) {
        char cand[PATH_MAX];
        if (snprintf(cand, sizeof cand, "%s/%s", cur, p->part[i]) >= (int)sizeof cand) {
            errno = ENAMETOOLONG;
            return -1;
        }
        struct stat st;
        if (lstat(cand, &st)) return -1;
        if (S_ISLNK(st.st_mode)) {
            char rp[PATH_MAX];
            if (!realpath(cand, rp)) return -1;
            if (!inside_root(r->root, rp)) { errno = EACCES; return -1; }
            if (strlen(rp) >= sizeof cur) { errno = ENAMETOOLONG; return -1; }
            strcpy(cur, rp);
        } else {
            if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
            if (strlen(cand) >= sizeof cur) { errno = ENAMETOOLONG; return -1; }
            strcpy(cur, cand);
        }
    }
    strcpy(l->parent, cur);
    l->isroot = p->n == 0;
    if (l->isroot) l->leaf[0] = 0;
    else {
        if (strlen(p->part[p->n - 1]) > NAME_MAX) { errno = ENAMETOOLONG; return -1; }
        strcpy(l->leaf, p->part[p->n - 1]);
    }
    return 0;
}
static int follow_leaf(Root *r, Loc *l, char *out, struct stat *stp) {
    if (l->isroot) {
        if (strlen(r->root) >= PATH_MAX) { errno = ENAMETOOLONG; return -1; }
        strcpy(out, r->root);
        if (stp && stat(out, stp)) return -1;
        return 0;
    }
    char cand[PATH_MAX];
    if (snprintf(cand, sizeof cand, "%s/%s", l->parent, l->leaf) >= (int)sizeof cand) {
        errno = ENAMETOOLONG;
        return -1;
    }
    struct stat st;
    if (lstat(cand, &st)) return -1;
    if (S_ISLNK(st.st_mode)) {
        char rp[PATH_MAX];
        if (!realpath(cand, rp)) return -1;
        if (!inside_root(r->root, rp)) { errno = EACCES; return -1; }
        if (strlen(rp) >= PATH_MAX) { errno = ENAMETOOLONG; return -1; }
        strcpy(out, rp);
        if (stp && stat(out, stp)) return -1;
        return 0;
    }
    strcpy(out, cand);
    if (stp) *stp = st;
    return 0;
}
static int open_parent(Loc *l) {
    return open(l->parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}
static int leaf_stat(int pfd, Loc *l, struct stat *st) {
    if (l->isroot) return stat(l->parent, st);
    return fstatat(pfd, l->leaf, st, AT_SYMLINK_NOFOLLOW);
}
static int check_leaf_link(Root *r, Loc *l) {
    if (l->isroot) return 0;
    char target[PATH_MAX];
    struct stat st;
    if (follow_leaf(r, l, target, &st)) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    return 0;
}
// Open the leaf through its parent fd, without following a final symlink: an internal
// symlink is opened at its validated target (still O_NOFOLLOW, so a swap to a link fails).
static int open_leaf(Root *r, Loc *l, int pfd, struct stat *st) {
    if (l->isroot) {
        int fd = open(l->parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0 && st && fstat(fd, st)) { int e = errno; close(fd), errno = e; return -1; }
        return fd;
    }
    struct stat lst;
    if (fstatat(pfd, l->leaf, &lst, AT_SYMLINK_NOFOLLOW)) return -1;
    int fd;
    if (!S_ISLNK(lst.st_mode)) {
        fd = openat(pfd, l->leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    } else {
        char path[PATH_MAX];
        struct stat tst;
        if (follow_leaf(r, l, path, &tst)) return -1;
        fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    }
    if (fd < 0) return -1;
    struct stat fst;
    if (fstat(fd, &fst)) { int e = errno; close(fd), errno = e; return -1; }
    if (!S_ISREG(fst.st_mode) && !S_ISDIR(fst.st_mode)) { close(fd), errno = EACCES; return -1; }
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) { int e = errno; close(fd), errno = e; return -1; }
    if (st) *st = fst;
    return fd;
}
static int write_fd(int fd, const u8 *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (!w) { errno = EIO; return -1; }
        p += w, n -= (size_t)w;
    }
    return 0;
}
static int make_temp(int pfd, char *name, size_t n) {
    for (int i = 0; i < 100; i++) {
        snprintf(name, n, ".sfdav-%08x-%08x", (unsigned)arc4random(), (unsigned)arc4random());
        int fd = openat(pfd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    errno = EEXIST;
    return -1;
}
static int rm_rf_at(int parentfd, const char *name, int depth) {
    if (depth > RM_DEPTH) { errno = ELOOP; return -1; }
    struct stat st;
    if (fstatat(parentfd, name, &st, AT_SYMLINK_NOFOLLOW)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return unlinkat(parentfd, name, 0);
    int fd = openat(parentfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *d = fdopendir(fd);
    if (!d) { int e = errno; close(fd); errno = e; return -1; }
    int err = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (rm_rf_at(dirfd(d), e->d_name, depth + 1)) { err = errno; break; }
    }
    closedir(d);
    if (err) { errno = err; return -1; }
    if (unlinkat(parentfd, name, AT_REMOVEDIR)) return errno == ENOENT ? 0 : -1;
    return 0;
}
static int copy_file_to(int srcfd, const struct stat *sst, int dst_pfd, const char *dstleaf) {
    char tmp[128];
    int out = make_temp(dst_pfd, tmp, sizeof tmp);
    if (out < 0) return -1;
    u8 *buf = malloc(65536); // heap: this runs at the bottom of copy_tree's stack
    if (!buf) { int e = errno; close(out), unlinkat(dst_pfd, tmp, 0), errno = e; return -1; }
    for (;;) {
        ssize_t r = read(srcfd, buf, 65536);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(buf);
            close(out), unlinkat(dst_pfd, tmp, 0), errno = e;
            return -1;
        }
        if (!r) break;
        if (write_fd(out, buf, (size_t)r)) {
            int e = errno;
            free(buf);
            close(out), unlinkat(dst_pfd, tmp, 0), errno = e;
            return -1;
        }
    }
    free(buf);
    (void)fchmod(out, sst->st_mode & 0777);
    struct timespec ts[2] = {sst->st_atimespec, sst->st_mtimespec};
    (void)futimens(out, ts);
    if (close(out)) {
        int e = errno;
        unlinkat(dst_pfd, tmp, 0), errno = e;
        return -1;
    }
    if (renameat(dst_pfd, tmp, dst_pfd, dstleaf)) {
        int e = errno;
        unlinkat(dst_pfd, tmp, 0), errno = e;
        return -1;
    }
    return 0;
}
static int copy_tree(Root *r, const char *srcpath, int dst_pfd, const char *dstleaf, int depth) {
    if (depth > COPY_DEPTH) { errno = ELOOP; return -1; }
    int srcfd = open(srcpath, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (srcfd < 0) return -1;
    if (mkdirat(dst_pfd, dstleaf, 0777)) { int e = errno; close(srcfd), errno = e; return -1; }
    int dfd = openat(dst_pfd, dstleaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) { int e = errno; close(srcfd), errno = e; return -1; }
    DIR *d = fdopendir(srcfd);
    if (!d) { int e = errno; close(srcfd), close(dfd), errno = e; return -1; }
    int err = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int sfd = dirfd(d);
        struct stat st;
        if (fstatat(sfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW)) { err = errno; break; }
        if (S_ISLNK(st.st_mode)) {
            char cand[PATH_MAX], rp[PATH_MAX];
            if (snprintf(cand, sizeof cand, "%s/%s", srcpath, e->d_name) >= (int)sizeof cand) { err = ENAMETOOLONG; break; }
            if (!realpath(cand, rp) || !inside_root(r->root, rp)) continue;
            if (stat(rp, &st)) continue;
            if (!S_ISREG(st.st_mode)) continue;
            int f = open(rp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (f < 0) { err = errno; break; }
            if (copy_file_to(f, &st, dfd, e->d_name)) { err = errno; close(f); break; }
            close(f);
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            char child[PATH_MAX];
            if (snprintf(child, sizeof child, "%s/%s", srcpath, e->d_name) >= (int)sizeof child) { err = ENAMETOOLONG; break; }
            if (copy_tree(r, child, dfd, e->d_name, depth + 1)) { err = errno; break; }
        } else if (S_ISREG(st.st_mode)) {
            int f = openat(sfd, e->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (f < 0) { err = errno; break; }
            if (copy_file_to(f, &st, dfd, e->d_name)) { err = errno; close(f); break; }
            close(f);
        }
    }
    closedir(d);
    close(dfd);
    if (err) {
        rm_rf_at(dst_pfd, dstleaf, 0);
        errno = err;
        return -1;
    }
    return 0;
}

/* ---- URL hrefs and XML properties ---- */
static int enc_add(const char *s, char *out, int n, int cap) {
    static const char hx[] = "0123456789ABCDEF";
    for (const u8 *p = (const u8 *)s; *p; p++) {
        int ch = *p;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            if (n + 2 > cap) return -1;
            out[n++] = (char)ch;
        } else {
            if (n + 4 > cap) return -1;
            out[n++] = '%', out[n++] = hx[ch >> 4], out[n++] = hx[ch & 15];
        }
    }
    return n;
}
static int make_href(Root *r, Path *p, const char *child, int isdir, char *out, int cap) {
    int n = 0;
    if (n + 1 > cap) return -1;
    out[n++] = '/';
    if (aliased) {
        n = enc_add("_mac", out, n, cap);
        if (n < 0 || n + 1 > cap) return -1;
        out[n++] = '/';
    }
    int first = 1;
    if (r && r->vname[0]) {
        n = enc_add(r->vname, out, n, cap);
        if (n < 0) return -1;
        first = 0;
    }
    for (int i = 0; i < p->n; i++) {
        if (!first) {
            if (n + 1 > cap) return -1;
            out[n++] = '/';
        }
        first = 0;
        n = enc_add(p->part[i], out, n, cap);
        if (n < 0) return -1;
    }
    if (child) {
        if (!first && out[n - 1] != '/') {
            if (n + 1 > cap) return -1;
            out[n++] = '/';
        }
        first = 0;
        n = enc_add(child, out, n, cap);
        if (n < 0) return -1;
    }
    if (isdir && n > 0 && out[n - 1] != '/') {
        if (n + 1 > cap) return -1;
        out[n++] = '/';
    }
    if (n >= cap) return -1;
    out[n] = 0;
    return n;
}
static const char *content_type(const char *name, int isdir) {
    if (isdir) return "httpd/unix-directory";
    const char *dot = strrchr(name, '.');
    if (!dot) return "application/octet-stream";
    dot++;
    if (!strcasecmp(dot, "txt") || !strcasecmp(dot, "log") || !strcasecmp(dot, "md")) return "text/plain; charset=utf-8";
    if (!strcasecmp(dot, "html") || !strcasecmp(dot, "htm")) return "text/html; charset=utf-8";
    if (!strcasecmp(dot, "css")) return "text/css; charset=utf-8";
    if (!strcasecmp(dot, "js")) return "application/javascript";
    if (!strcasecmp(dot, "json")) return "application/json";
    if (!strcasecmp(dot, "xml")) return "application/xml";
    if (!strcasecmp(dot, "jpg") || !strcasecmp(dot, "jpeg")) return "image/jpeg";
    if (!strcasecmp(dot, "png")) return "image/png";
    if (!strcasecmp(dot, "gif")) return "image/gif";
    if (!strcasecmp(dot, "svg")) return "image/svg+xml";
    if (!strcasecmp(dot, "pdf")) return "application/pdf";
    if (!strcasecmp(dot, "zip")) return "application/zip";
    if (!strcasecmp(dot, "mp4")) return "video/mp4";
    if (!strcasecmp(dot, "mp3")) return "audio/mpeg";
    return "application/octet-stream";
}
static int prop_id(const char *name) {
    if (!strcmp(name, "displayname")) return 1;
    if (!strcmp(name, "resourcetype")) return 2;
    if (!strcmp(name, "getcontentlength")) return 3;
    if (!strcmp(name, "getlastmodified")) return 4;
    if (!strcmp(name, "creationdate")) return 5;
    if (!strcmp(name, "getcontenttype")) return 6;
    if (!strcmp(name, "getetag")) return 7;
    if (!strcmp(name, "Win32CreationTime")) return 8;
    if (!strcmp(name, "Win32LastAccessTime")) return 9;
    if (!strcmp(name, "Win32LastModifiedTime")) return 10;
    if (!strcmp(name, "Win32FileAttributes")) return 11;
    if (!strcmp(name, "supportedlock")) return 12;
    if (!strcmp(name, "lockdiscovery")) return 13;
    return 0;
}
static int is_win32_prop(const char *name) { return !strncmp(name, "Win32", 5); }
static void prop_open(Buf *b, const char *ns, const char *name) {
    if (!strcmp(ns, "DAV:")) bprintf(b, "<D:%s>", name);
    else if (!strcmp(ns, "urn:schemas-microsoft-com:")) bprintf(b, "<M:%s>", name);
    else if (!*ns) bprintf(b, "<%s>", name);
    else {
        bprintf(b, "<X:%s xmlns:X=\"", name);
        xml_esc(b, ns);
        bs(b, "\">");
    }
}
static void prop_close(Buf *b, const char *ns, const char *name) {
    if (!strcmp(ns, "DAV:")) bprintf(b, "</D:%s>", name);
    else if (!strcmp(ns, "urn:schemas-microsoft-com:")) bprintf(b, "</M:%s>", name);
    else if (!*ns) bprintf(b, "</%s>", name);
    else bprintf(b, "</X:%s>", name);
}
static void prop_empty(Buf *b, const char *ns, const char *name) {
    if (!strcmp(ns, "DAV:")) bprintf(b, "<D:%s/>", name);
    else if (!strcmp(ns, "urn:schemas-microsoft-com:")) bprintf(b, "<M:%s/>", name);
    else if (!*ns) bprintf(b, "<%s/>", name);
    else {
        bprintf(b, "<X:%s xmlns:X=\"", name);
        xml_esc(b, ns);
        bs(b, "\"/>");
    }
}
static long long birth_time(const struct stat *st) {
    time_t t = st->st_birthtimespec.tv_sec;
    return (long long)(t ? t : st->st_mtime);
}
static void prop_value(Buf *b, const char *ns, const char *name, const char *display,
                       const struct stat *st, int isdir, int empty) {
    if (empty) { prop_empty(b, ns, name); return; }
    int id = prop_id(name);
    if (id == 2) {
        prop_open(b, ns, name);
        if (isdir) bs(b, "<D:collection/>");
        prop_close(b, ns, name);
        return;
    }
    if (id == 12) {
        prop_open(b, ns, name);
        bs(b, "<D:lockentry><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype></D:lockentry>");
        prop_close(b, ns, name);
        return;
    }
    if (id == 13) {
        prop_open(b, ns, name);
        prop_close(b, ns, name);
        return;
    }
    prop_open(b, ns, name);
    char t[96];
    if (id == 1) xml_esc(b, display);
    else if (id == 3) bprintf(b, "%lld", isdir ? 0LL : (long long)st->st_size);
    else if (id == 4) { rfc1123(st->st_mtime, t, sizeof t); bs(b, t); }
    else if (id == 5) { iso8601((time_t)birth_time(st), t, sizeof t); bs(b, t); }
    else if (id == 6) bs(b, content_type(display, isdir));
    else if (id == 7) { etag_of(st, t, sizeof t); bs(b, t); }
    else if (id == 8) { rfc1123((time_t)birth_time(st), t, sizeof t); bs(b, t); }
    else if (id == 9) { rfc1123(st->st_atime, t, sizeof t); bs(b, t); }
    else if (id == 10) { rfc1123(st->st_mtime, t, sizeof t); bs(b, t); }
    else if (id == 11) {
        unsigned a = isdir ? 0x10u : 0x20u;
        if (!(st->st_mode & 0222)) a |= 0x01u;
        bprintf(b, "%08X", a);
    }
    prop_close(b, ns, name);
}
static void add_propfind_response(Buf *b, const char *href, const char *display,
                                  const struct stat *st, int isdir, PropReq *pr) {
    bs(b, "<D:response><D:href>");
    xml_esc(b, href);
    bs(b, "</D:href><D:propstat><D:prop>");
    Buf unk = {0};
    if (pr->all) {
        static const char *names[] = {
            "displayname", "resourcetype", "getcontentlength", "getlastmodified", "creationdate",
            "getcontenttype", "getetag", "supportedlock", "lockdiscovery",
            "Win32CreationTime", "Win32LastAccessTime", "Win32LastModifiedTime", "Win32FileAttributes"
        };
        for (size_t i = 0; i < sizeof names / sizeof *names; i++)
            prop_value(b, is_win32_prop(names[i]) ? "urn:schemas-microsoft-com:" : "DAV:",
                       names[i], display, st, isdir, pr->propname);
    } else {
        for (int i = 0; i < pr->n; i++) {
            const char *ns = pr->p[i].ns;
            const char *name = pr->p[i].name;
            const char *outns = ns;
            if (prop_id(name)) {
                if (!*outns) outns = is_win32_prop(name) ? "urn:schemas-microsoft-com:" : "DAV:";
                prop_value(b, outns, name, display, st, isdir, pr->propname);
            } else
                prop_empty(&unk, outns, name);
        }
    }
    bs(b, "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>");
    if (unk.n && !unk.bad) {
        bs(b, "<D:propstat><D:prop>");
        bput(b, unk.p, unk.n);
        bs(b, "</D:prop><D:status>HTTP/1.1 404 Not Found</D:status></D:propstat>");
    }
    free(unk.p);
    bs(b, "</D:response>\n");
}
static const char *leaf_display(Root *r, Path *p) {
    if (p->n) return p->part[p->n - 1];
    if (r->vname[0]) return r->vname;
    const char *slash = strrchr(r->root, '/');
    if (!slash || !slash[1]) return "/";
    return slash + 1;
}

/* ---- XML request parsing ---- */
static const char *find_bytes(const char *h, size_t hn, const char *n, size_t nn) {
    if (nn > hn) return 0;
    for (size_t i = 0; i + nn <= hn; i++)
        if (!memcmp(h + i, n, nn)) return h + i;
    return 0;
}
typedef struct { char pfx[32], uri[160]; } NsDef;
static int parse_ns(const char *xml, int len, NsDef *ns, int max) {
    int n = 0;
    for (int i = 0; i + 5 <= len; i++) {
        if (strncmp(xml + i, "xmlns", 5)) continue;
        if (i && !isspace((u8)xml[i - 1]) && xml[i - 1] != '<') continue;
        int j = i + 5;
        char pfx[32] = {0};
        int pl = 0;
        if (j < len && xml[j] == ':') {
            j++;
            while (j < len && (isalnum((u8)xml[j]) || xml[j] == '_' || xml[j] == '-' || xml[j] == '.')) {
                if (pl < 31) pfx[pl++] = xml[j];
                j++;
            }
            pfx[pl] = 0;
        }
        while (j < len && isspace((u8)xml[j])) j++;
        if (j >= len || xml[j] != '=') continue;
        j++;
        while (j < len && isspace((u8)xml[j])) j++;
        if (j >= len || (xml[j] != '"' && xml[j] != '\'')) continue;
        char q = xml[j++];
        int start = j;
        while (j < len && xml[j] != q) j++;
        if (j >= len) break;
        int ul = j - start;
        if (ul > 150) ul = 150;
        if (n < max) {
            strcpy(ns[n].pfx, pfx);
            memcpy(ns[n].uri, xml + start, (size_t)ul);
            ns[n].uri[ul] = 0;
            n++;
        }
        i = j;
    }
    return n;
}
static const char *find_ns(NsDef *ns, int n, const char *pfx) {
    for (int i = 0; i < n; i++)
        if (!strcmp(ns[i].pfx, pfx)) return ns[i].uri;
    return "";
}
static void parse_prop_req(const char *xml, int len, PropReq *pr) {
    NsDef ns[32];
    int nns = parse_ns(xml, len, ns, 32);
    memset(pr, 0, sizeof *pr);
    int inprop = 0, edepth = 0;
    for (int i = 0; i < len;) {
        if (xml[i] != '<') { i++; continue; }
        if (i + 4 <= len && !strncmp(xml + i, "<!--", 4)) {
            const char *e = find_bytes(xml + i + 4, (size_t)(len - (i + 4)), "-->", 3);
            if (!e) break;
            i = (int)(e - xml) + 3;
            continue;
        }
        if (i + 2 <= len && xml[i + 1] == '?') {
            const char *e = find_bytes(xml + i + 2, (size_t)(len - (i + 2)), "?>", 2);
            if (!e) break;
            i = (int)(e - xml) + 2;
            continue;
        }
        int closing = (i + 1 < len && xml[i + 1] == '/');
        int j = i + 1 + closing;
        int s = j;
        while (j < len && !isspace((u8)xml[j]) && xml[j] != '/' && xml[j] != '>') j++;
        if (j >= len) break;
        char qname[128];
        int ql = smaller(j - s, 127);
        memcpy(qname, xml + s, (size_t)ql);
        qname[ql] = 0;
        int k = j;
        char quote = 0;
        while (k < len) {
            char ch = xml[k];
            if (quote) {
                if (ch == quote) quote = 0;
            } else if (ch == '"' || ch == '\'') quote = ch;
            else if (ch == '>') break;
            k++;
        }
        if (k >= len) break;
        int self = (k > i && xml[k - 1] == '/');
        char *colon = strchr(qname, ':');
        const char *local = colon ? colon + 1 : qname;
        const char *uri;
        if (colon) {
            char pfx[32];
            int pl = smaller((int)(colon - qname), 31);
            memcpy(pfx, qname, (size_t)pl);
            pfx[pl] = 0;
            uri = find_ns(ns, nns, pfx);
        } else
            uri = find_ns(ns, nns, "");
        if (!strcmp(local, "prop")) {
            if (closing) { inprop = 0; edepth = 0; }
            else if (!self) { inprop = 1; edepth = 0; }
        } else if (!strcmp(local, "allprop") && !closing) {
            pr->all = 1;
        } else if (!strcmp(local, "propname") && !closing) {
            pr->all = 1, pr->propname = 1;
        } else if (inprop) {
            if (!edepth) {
                if (!closing) {
                    if (pr->n < 64) {
                        strncpy(pr->p[pr->n].ns, uri, sizeof pr->p[0].ns - 1);
                        pr->p[pr->n].ns[sizeof pr->p[0].ns - 1] = 0;
                        strncpy(pr->p[pr->n].name, local, sizeof pr->p[0].name - 1);
                        pr->p[pr->n].name[sizeof pr->p[0].name - 1] = 0;
                        pr->n++;
                    }
                    if (!self) edepth = 1;
                }
            } else {
                if (closing) edepth--;
                else if (!self) edepth++;
            }
        }
        i = k + 1;
    }
}

/* ---- methods ---- */
static int propfind_body(Buf *b, Root *r, Path *p, const char *path, const struct stat *lst,
                         int isdir, PropReq *pr, int depth) {
    bs(b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\" xmlns:M=\"urn:schemas-microsoft-com:\">\n");
    char href[4096];
    if (make_href(r, p, 0, isdir, href, sizeof href) < 0) return 400;
    add_propfind_response(b, href, leaf_display(r, p), lst, isdir, pr);
    if (isdir && depth != 0) {
        int dfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dfd < 0) return fsstatus(errno);
        DIR *d = fdopendir(dfd);
        if (!d) { close(dfd); return 500; }
        struct dirent *e;
        while (!b->bad && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char childpath[PATH_MAX];
            if (snprintf(childpath, sizeof childpath, "%s/%s", path, e->d_name) >= (int)sizeof childpath) continue;
            struct stat st;
            if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
            if (S_ISLNK(st.st_mode)) {
                char rp[PATH_MAX];
                if (!realpath(childpath, rp) || !inside_root(r->root, rp)) continue;
                if (stat(rp, &st)) continue;
            }
            char chref[4096];
            if (make_href(r, p, e->d_name, isdir_mode(st.st_mode), chref, sizeof chref) < 0) continue;
            add_propfind_response(b, chref, e->d_name, &st, isdir_mode(st.st_mode), pr);
        }
        closedir(d);
    }
    bs(b, "</D:multistatus>\n");
    return 0;
}
static int do_propfind(Conn *c, Root *r, Req *req, Path *p) {
    char *xml = 0;
    int xlen = 0;
    int st = read_small(c, req, BODY_LIMIT, &xml, &xlen);
    if (st) return reply_empty(c, req, st, 0);
    PropReq pr;
    if (!xlen) pr.all = 1, pr.n = 0, pr.propname = 0;
    else parse_prop_req(xml, xlen, &pr);
    free(xml);
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 404 : fsstatus(e), 0);
    }
    char path[PATH_MAX];
    struct stat lst;
    if (follow_leaf(r, &l, path, &lst)) {
        int e = errno;
        return reply_empty(c, req, fsstatus(e), 0);
    }
    int isdir = isdir_mode(lst.st_mode);
    Buf out = {.stream = 1};
    int code = propfind_body(&out, r, p, path, &lst, isdir, &pr, req->depth);
    const char *extra = "Content-Type: application/xml; charset=utf-8\r\n";
    int rc;
    if (code || out.bad || (out.spill && fseeko(out.spill, 0, SEEK_SET)))
        rc = reply_empty(c, req, code ? code : 500, 0);
    else if (!out.spill)
        rc = reply_body(c, req, 207, extra, out.p, out.n);
    else {
        if (has_body(req) && !req->body_read) c->keep = 0;
        rc = send_head(c, 207, extra, out.n);
        for (size_t left = out.n; !rc && left;) {
            size_t n = left < out.cap ? left : out.cap;
            if (fread(out.p, 1, n, out.spill) != n || send_all(c->fd, out.p, n)) rc = -1;
            left -= n;
        }
    }
    if (out.spill) fclose(out.spill);
    free(out.p);
    return rc;
}
static int do_get(Conn *c, Req *req, Root *r, Path *p, int head) {
    if (has_body(req) && !req->body_read) c->keep = 0;
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 404 : fsstatus(e), 0);
    }
    int pfd = open_parent(&l);
    if (pfd < 0) return reply_empty(c, req, fsstatus(errno), 0);
    struct stat st;
    int fd = open_leaf(r, &l, pfd, &st); // opened before any headers are sent
    if (fd < 0) { int e = errno; close(pfd); return reply_empty(c, req, fsstatus(e), 0); }
    if (isdir_mode(st.st_mode)) {
        char href[4096];
        if (make_href(r, p, 0, 1, href, sizeof href) < 0) { close(fd), close(pfd); return reply_empty(c, req, 400, 0); }
        Buf b = {0};
        bs(&b, "<!doctype html><html><head><meta charset=\"utf-8\"><title>");
        xml_esc(&b, leaf_display(r, p));
        bs(&b, "</title></head><body><h1>");
        xml_esc(&b, href);
        bs(&b, "</h1><ul>");
        DIR *d = fdopendir(fd);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                struct stat cst;
                if (fstatat(dirfd(d), e->d_name, &cst, AT_SYMLINK_NOFOLLOW)) continue;
                if (S_ISLNK(cst.st_mode)) { // like PROPFIND: no names for links out of the share
                    char childpath[PATH_MAX], rp[PATH_MAX];
                    int m = l.isroot ? snprintf(childpath, sizeof childpath, "%s/%s", r->root, e->d_name)
                                     : snprintf(childpath, sizeof childpath, "%s/%s/%s", l.parent, l.leaf, e->d_name);
                    if (m >= (int)sizeof childpath || !realpath(childpath, rp) || !inside_root(r->root, rp)) continue;
                    if (stat(rp, &cst)) continue;
                }
                char child[4096];
                if (make_href(r, p, e->d_name, isdir_mode(cst.st_mode), child, sizeof child) < 0) continue;
                bs(&b, "<li><a href=\"");
                xml_esc(&b, child);
                bs(&b, "\">");
                xml_esc(&b, e->d_name);
                bs(&b, "</a></li>");
            }
            closedir(d);
        } else
            close(fd);
        bs(&b, "</ul></body></html>\n");
        close(pfd);
        if (b.bad) { free(b.p); return reply_empty(c, req, 500, 0); }
        int rc = respond(c, 200, "Content-Type: text/html; charset=utf-8\r\n", b.p, b.n, head);
        free(b.p);
        return rc;
    }
    if (!S_ISREG(st.st_mode)) { close(fd), close(pfd); return reply_empty(c, req, 403, 0); }
    char extra[1024], date[64], et[96];
    rfc1123(st.st_mtime, date, sizeof date);
    etag_of(&st, et, sizeof et);
    if (req->if_match[0] && !etag_match(req->if_match, et, 0)) {
        close(fd), close(pfd);
        return reply_empty(c, req, 412, 0);
    }
    int notmod = 0;
    if (req->if_none[0]) {
        if (etag_match(req->if_none, et, 1)) notmod = 1;
    } else if (req->if_mod[0]) {
        time_t since;
        if (!http_date(req->if_mod, &since) && st.st_mtime <= since) notmod = 1;
    }
    if (notmod) {
        snprintf(extra, sizeof extra, "Accept-Ranges: bytes\r\nLast-Modified: %s\r\nETag: %s\r\n", date, et);
        close(fd), close(pfd);
        return send_head(c, 304, extra, -1);
    }
    long long size = (long long)st.st_size;
    long long start = 0, end = size - 1;
    int status = 200;
    if (req->range[0]) {
        const char *v = req->range;
        if (strncasecmp(v, "bytes=", 6)) goto rangebad;
        v += 6;
        if (strchr(v, ',')) goto rangebad;
        const char *dash = strchr(v, '-');
        if (!dash) goto rangebad;
        char *ep = 0;
        if (dash == v) {
            errno = 0;
            long long suf = strtoll(dash + 1, &ep, 10);
            if (errno || ep == dash + 1 || *ep || suf <= 0 || size <= 0)
                goto rangebad;
            start = suf >= size ? 0 : size - suf;
            end = size - 1;
        } else {
            errno = 0;
            long long a = strtoll(v, &ep, 10);
            if (errno || ep != dash || a < 0) goto rangebad;
            start = a;
            if (dash[1]) {
                errno = 0;
                long long b = strtoll(dash + 1, &ep, 10);
                if (errno || ep == dash + 1 || *ep || b < 0)
                    goto rangebad;
                end = b;
            } else
                end = size - 1;
            if (start >= size || end < start) goto rangebad;
            if (end >= size) end = size - 1;
        }
        status = 206;
    }
    if (size == 0) start = 0, end = -1;
    long long len = end >= start ? end - start + 1 : 0;
    int n = snprintf(extra, sizeof extra, "Content-Type: %s\r\nAccept-Ranges: bytes\r\nLast-Modified: %s\r\nETag: %s\r\n",
                     content_type(leaf_display(r, p), 0), date, et);
    if (status == 206)
        n += snprintf(extra + n, sizeof extra - (size_t)n, "Content-Range: bytes %lld-%lld/%lld\r\n", start, end, size);
    u8 *buf = 0;
    if (!head && len > 0 && !(buf = malloc(IO_CHUNK))) {
        close(fd), close(pfd);
        return reply_empty(c, req, 500, 0);
    }
    if (send_head(c, status, extra, len)) { free(buf), close(fd), close(pfd); return -1; }
    if (head || !len) { free(buf), close(fd), close(pfd); return 0; }
    if (lseek(fd, (off_t)start, SEEK_SET) < 0) { free(buf), close(fd), close(pfd); c->keep = 0; return -1; }
    long long left = len;
    int rc = 0;
    while (left > 0) {
        int want = left < (long long)IO_CHUNK ? (int)left : IO_CHUNK;
        ssize_t k = read(fd, buf, (size_t)want);
        if (k < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }
        if (!k) { rc = -1; break; }
        if (send_all(c->fd, buf, (size_t)k)) { rc = -1; break; }
        left -= k;
    }
    free(buf);
    close(fd), close(pfd);
    if (rc < 0) c->keep = 0;
    return rc;
rangebad:
    close(fd), close(pfd);
    return reply_empty(c, req, 416, "Content-Range: bytes */*\r\n");
}
static int do_put(Conn *c, Root *r, Req *req, Path *p) {
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    if (l.isroot) return reply_empty(c, req, 405, 0);
    int pfd = open_parent(&l);
    if (pfd < 0) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e), 0);
    }
    struct stat st;
    int existed = !leaf_stat(pfd, &l, &st);
    int code = 0;
    if (existed) {
        if (S_ISDIR(st.st_mode)) { close(pfd); return reply_empty(c, req, 405, 0); }
        if (S_ISLNK(st.st_mode)) {
            if (check_leaf_link(r, &l)) {
                int e = errno;
                close(pfd);
                return reply_empty(c, req, fsstatus(e), 0);
            }
        }
    }
    if (req->if_match[0]) {
        char et[96];
        if (!existed) {
            close(pfd);
            return reply_empty(c, req, 412, 0);
        }
        etag_of(&st, et, sizeof et);
        if (!etag_match(req->if_match, et, 0)) {
            close(pfd);
            return reply_empty(c, req, 412, 0);
        }
    }
    if (req->if_none[0] && existed) {
        char et[96];
        etag_of(&st, et, sizeof et);
        if (etag_match(req->if_none, et, 1)) {
            close(pfd);
            return reply_empty(c, req, 412, 0);
        }
    }
    char tmp[128];
    int fd = make_temp(pfd, tmp, sizeof tmp);
    if (fd < 0) {
        int e = errno;
        close(pfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    u8 *buf = malloc(IO_CHUNK);
    if (!buf) {
        close(fd), unlinkat(pfd, tmp, 0), close(pfd);
        return reply_empty(c, req, 500, 0);
    }
    Body b;
    body_init(&b, c, req);
    for (;;) {
        int k = body_read(&b, buf, IO_CHUNK);
        if (k < 0) {
            req->body_read = 0;
            code = 400;
            break;
        }
        if (!k) break;
        if (write_fd(fd, buf, (size_t)k)) {
            code = fsstatus(errno);
            if (code == 404) code = 500;
            break;
        }
    }
    free(buf);
    if (!code && b.done) req->body_read = 1;
    if (!code) {
        if (close(fd)) { code = fsstatus(errno); if (code == 404) code = 500; }
        fd = -1;
    } else if (fd >= 0) {
        close(fd);
        fd = -1;
    }
    if (code) {
        unlinkat(pfd, tmp, 0);
        close(pfd);
        return reply_empty(c, req, code, 0);
    }
    if (renameat(pfd, tmp, pfd, l.leaf)) {
        int e = errno;
        unlinkat(pfd, tmp, 0);
        close(pfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    char extra[256] = {0};
    struct stat nst;
    if (!leaf_stat(pfd, &l, &nst)) {
        char date[64], et[96];
        rfc1123(nst.st_mtime, date, sizeof date);
        etag_of(&nst, et, sizeof et);
        snprintf(extra, sizeof extra, "Last-Modified: %s\r\nETag: %s\r\n", date, et);
    }
    close(pfd);
    return reply_empty(c, req, existed ? 204 : 201, extra);
}
static int do_delete(Conn *c, Root *r, Req *req, Path *p) {
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 404 : fsstatus(e), 0);
    }
    if (l.isroot) return reply_empty(c, req, 403, 0);
    int pfd = open_parent(&l);
    if (pfd < 0) return reply_empty(c, req, fsstatus(errno), 0);
    struct stat st;
    if (leaf_stat(pfd, &l, &st)) {
        int e = errno, code = (e == ENOENT) ? 404 : fsstatus(e);
        close(pfd);
        return reply_empty(c, req, code, 0);
    }
    if (S_ISLNK(st.st_mode) && check_leaf_link(r, &l)) {
        int e = errno;
        close(pfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    if (rm_rf_at(pfd, l.leaf, 0)) {
        int e = errno, code = (e == ENOENT) ? 404 : fsstatus(e);
        close(pfd);
        return reply_empty(c, req, code, 0);
    }
    close(pfd);
    return reply_empty(c, req, 204, 0);
}
static int do_mkcol(Conn *c, Root *r, Req *req, Path *p) {
    char *xml = 0;
    int xlen = 0, st = 0;
    if (has_body(req)) {
        st = read_small(c, req, 1024, &xml, &xlen);
        if (st) return reply_empty(c, req, st, 0);
        if (xlen > 0) { free(xml); return reply_empty(c, req, 415, 0); }
        free(xml);
    }
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    if (l.isroot) return reply_empty(c, req, 405, 0);
    int pfd = open_parent(&l);
    if (pfd < 0) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e), 0);
    }
    struct stat est;
    if (!leaf_stat(pfd, &l, &est)) {
        close(pfd);
        return reply_empty(c, req, 405, 0);
    }
    if (mkdirat(pfd, l.leaf, 0777)) {
        int e = errno;
        close(pfd);
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    close(pfd);
    return reply_empty(c, req, 201, 0);
}
static int norm_path(const char *in, char *out, size_t cap) { // absolute only: fold "." and ".."
    if (in[0] != '/' || strlen(in) >= PATH_MAX) return -1;
    char tmp[PATH_MAX];
    strcpy(tmp, in);
    char *part[256];
    int n = 0;
    char *save = 0;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(0, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (n) n--; continue; }
        if (n >= 256) return -1;
        part[n++] = t;
    }
    if (!n) {
        if (cap < 2) return -1;
        out[0] = '/', out[1] = 0;
        return 0;
    }
    size_t pos = 0;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(part[i]);
        if (pos + 1 + len + 1 > cap) return -1;
        out[pos++] = '/';
        memcpy(out + pos, part[i], len), pos += len;
    }
    out[pos] = 0;
    return 0;
}
// Would this symlink target placed under parent point outside the share?
static int link_ok_at(Root *r, const char *target, const char *parent) {
    if (target[0] == '/') {
        char rp[PATH_MAX], norm[PATH_MAX];
        const char *t = realpath(target, rp) ? rp : norm_path(target, norm, sizeof norm) ? NULL : norm;
        if (!t || !inside_root(r->root, t)) { errno = EACCES; return -1; }
        return 0;
    }
    char cand[PATH_MAX];
    if (snprintf(cand, sizeof cand, "%s/%s", parent, target) >= (int)sizeof cand) { errno = ENAMETOOLONG; return -1; }
    char rp[PATH_MAX];
    if (realpath(cand, rp)) {
        if (!inside_root(r->root, rp)) { errno = EACCES; return -1; }
        return 0;
    }
    char norm[PATH_MAX];
    if (norm_path(cand, norm, sizeof norm) || !inside_root(r->root, norm)) { errno = EACCES; return -1; }
    return 0;
}
static int move_link_ok(Root *r, int spfd, Loc *sl, Loc *dl) {
    char target[PATH_MAX];
    ssize_t n = readlinkat(spfd, sl->leaf, target, sizeof target - 1);
    if (n < 0) return -1;
    target[n] = 0;
    return link_ok_at(r, target, dl->parent);
}
// Moving a directory moves every symlink inside it to a new parent.
static int tree_links_ok(Root *r, const char *src, const char *dst, int depth) {
    if (depth > COPY_DEPTH) { errno = ELOOP; return -1; }
    int fd = open(src, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *d = fdopendir(fd);
    if (!d) { int e = errno; close(fd); errno = e; return -1; }
    int err = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sp[PATH_MAX], dp[PATH_MAX];
        if (snprintf(sp, sizeof sp, "%s/%s", src, e->d_name) >= (int)sizeof sp ||
            snprintf(dp, sizeof dp, "%s/%s", dst, e->d_name) >= (int)sizeof dp) {
            err = ENAMETOOLONG;
            break;
        }
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW)) { err = errno; break; }
        if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX];
            ssize_t n = readlinkat(dirfd(d), e->d_name, target, sizeof target - 1);
            if (n < 0) { err = errno; break; }
            target[n] = 0;
            if (link_ok_at(r, target, dst)) { err = errno; break; }
        } else if (S_ISDIR(st.st_mode)) {
            if (tree_links_ok(r, sp, dp, depth + 1)) { err = errno; break; }
        }
    }
    closedir(d);
    if (err) { errno = err; return -1; }
    return 0;
}
// Is the open directory fd the directory `top`, or somewhere below it? By identity, not by name: on a
// case-insensitive disk "dir" and "Dir" are one directory. When it cannot tell, it says yes.
static int is_under(int fd, const struct stat *top) {
    char path[PATH_MAX];
    if (fcntl(fd, F_GETPATH, path)) return 1;
    for (;;) {
        struct stat st;
        if (stat(path, &st)) return 1;
        if (st.st_dev == top->st_dev && st.st_ino == top->st_ino) return 1;
        char *cut = strrchr(path, '/');
        if (!cut || !path[1]) return 0;
        cut[cut == path] = 0;
    }
}
// Could rm_rf_at() delete all of this? Asked before anything is replaced, so that a locked file deep
// inside refuses the request instead of leaving half of the old directory behind.
static int rm_ok_at(int parentfd, const char *name, int depth) {
    if (depth > RM_DEPTH) { errno = ELOOP; return -1; }
    struct stat st;
    if (fstatat(parentfd, name, &st, AT_SYMLINK_NOFOLLOW)) return -1;
    if (st.st_flags & (UF_IMMUTABLE | UF_APPEND | SF_IMMUTABLE | SF_APPEND)) { errno = EPERM; return -1; }
    if (!S_ISDIR(st.st_mode)) return 0;
    int fd = openat(parentfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *d = fdopendir(fd);
    if (!d) { int e = errno; close(fd); errno = e; return -1; }
    int err = 0, n = 0;
    struct dirent *e;
    while (!err && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!n++ && faccessat(dirfd(d), ".", W_OK | X_OK, AT_EACCESS)) err = errno;
        else if (rm_ok_at(dirfd(d), e->d_name, depth + 1)) err = errno;
    }
    closedir(d);
    if (err) { errno = err; return -1; }
    return 0;
}
static int do_move_copy(Conn *c, Root *r, Req *req, Path *p, int ismove) {
    if (!req->has_dest || !req->dest[0]) return reply_empty(c, req, 400, 0);
    Path dp;
    int ps = parse_path(req->dest, &dp);
    if (ps) return reply_empty(c, req, ps, 0);
    if (dp.n && (!strcasecmp(dp.part[0], "_drop") || !strcasecmp(dp.part[0], "_out"))) return reply_empty(c, req, 403, 0);
    Path dsub;
    if (r->vname[0]) { // multi-share: the destination must name this same share, never another or the root
        if (!dp.n || strcasecmp(dp.part[0], r->vname)) return reply_empty(c, req, 403, 0);
        path_tail(&dp, 1, &dsub);
    } else
        dsub = dp;
    Loc sl, dl;
    if (resolve_parent(r, p, &sl)) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 404 : fsstatus(e), 0);
    }
    if (sl.isroot) return reply_empty(c, req, 403, 0);
    int spfd = open_parent(&sl);
    if (spfd < 0) { int e = errno; return reply_empty(c, req, fsstatus(e), 0); }
    struct stat sst, sraw;
    if (leaf_stat(spfd, &sl, &sst)) {
        int e = errno, code = e == ENOENT ? 404 : fsstatus(e);
        close(spfd);
        return reply_empty(c, req, code, 0);
    }
    sraw = sst;
    if (S_ISLNK(sst.st_mode) && check_leaf_link(r, &sl)) {
        int e = errno;
        close(spfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    if (resolve_parent(r, &dsub, &dl)) {
        int e = errno;
        close(spfd);
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    if (dl.isroot) { close(spfd); return reply_empty(c, req, 403, 0); }
    int dpfd = open_parent(&dl);
    if (dpfd < 0) {
        int e = errno;
        close(spfd);
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    int same = !strcmp(sl.parent, dl.parent) && !strcmp(sl.leaf, dl.leaf);
    if (same) {
        if (ismove) {
            close(spfd), close(dpfd);
            return reply_empty(c, req, 204, 0);
        }
        close(spfd), close(dpfd);
        return reply_empty(c, req, 403, 0);
    }
    struct stat dstst;
    int dexist = !leaf_stat(dpfd, &dl, &dstst);
    if (dexist) {
        if (S_ISLNK(dstst.st_mode) && check_leaf_link(r, &dl)) {
            int e = errno;
            close(spfd), close(dpfd);
            return reply_empty(c, req, fsstatus(e), 0);
        }
        if (!req->overwrite) {
            close(spfd), close(dpfd);
            return reply_empty(c, req, 412, 0);
        }
    }
    char spath[PATH_MAX], dpath[PATH_MAX];
    if (follow_leaf(r, &sl, spath, &sst)) {
        int e = errno;
        close(spfd), close(dpfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    if (snprintf(dpath, sizeof dpath, "%s/%s", dl.parent, dl.leaf) >= (int)sizeof dpath) {
        close(spfd), close(dpfd);
        return reply_empty(c, req, 400, 0);
    }
    size_t spl = strlen(spath);
    if ((!strncmp(dpath, spath, spl) && dpath[spl] == '/') || (S_ISDIR(sst.st_mode) && is_under(dpfd, &sst))) {
        close(spfd), close(dpfd);
        return reply_empty(c, req, 403, 0);
    }
    // Same inode at both ends (a case-only rename on case-insensitive APFS): deleting the
    // destination first would delete the source. MOVE renames in place; COPY is a no-op error.
    int sameinode = dexist && sraw.st_dev == dstst.st_dev && sraw.st_ino == dstst.st_ino;
    if (sameinode && !ismove) {
        close(spfd), close(dpfd);
        return reply_empty(c, req, 403, 0);
    }
    if (ismove && S_ISLNK(sraw.st_mode) && move_link_ok(r, spfd, &sl, &dl)) {
        int e = errno;
        close(spfd), close(dpfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    if (ismove && !S_ISLNK(sraw.st_mode) && S_ISDIR(sst.st_mode) && tree_links_ok(r, spath, dpath, 0)) {
        int e = errno;
        close(spfd), close(dpfd);
        return reply_empty(c, req, fsstatus(e), 0);
    }
    if (dexist && !sameinode) {
        if (S_ISDIR(dstst.st_mode)) {
            // the source itself, or the file its link leads to, inside what would be replaced
            size_t dpl = strlen(dpath);
            int in = (!strncmp(spath, dpath, dpl) && spath[dpl] == '/') || is_under(spfd, &dstst);
            char *cut = strrchr(spath, '/');
            if (!in && S_ISLNK(sraw.st_mode) && cut && cut > spath) {
                *cut = 0;
                int tfd = open(spath, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                *cut = '/';
                in = tfd < 0 || is_under(tfd, &dstst);
                if (tfd >= 0) close(tfd);
            }
            if (in) {
                close(spfd), close(dpfd);
                return reply_empty(c, req, 403, 0);
            }
        }
    }
    // What is being replaced stays until its replacement is in place. A rename swaps a file for a file
    // in one step; anything with a directory in it is set aside first, and put back if the rest fails.
    char aside[64] = "";
    int srcdir = ismove ? S_ISDIR(sraw.st_mode) : isdir_mode(sst.st_mode);
    if (dexist && !sameinode && (srcdir || S_ISDIR(dstst.st_mode))) {
        snprintf(aside, sizeof aside, ".sfdav-%08x-%08x", (unsigned)arc4random(), (unsigned)arc4random());
        if (rm_ok_at(dpfd, dl.leaf, 0) || renameat(dpfd, dl.leaf, dpfd, aside)) {
            int e = errno, code = fsstatus(e);
            close(spfd), close(dpfd);
            return reply_empty(c, req, code, 0);
        }
    }
    int err = 0;
    if (ismove) {
        if (renameat(spfd, sl.leaf, dpfd, dl.leaf)) err = errno;
    } else if (isdir_mode(sst.st_mode)) {
        if (req->depth == 0 ? mkdirat(dpfd, dl.leaf, 0777) : copy_tree(r, spath, dpfd, dl.leaf, 0)) err = errno;
    } else {
        struct stat fst;
        int sfd = open_leaf(r, &sl, spfd, &fst);
        if (sfd < 0 || copy_file_to(sfd, &fst, dpfd, dl.leaf)) err = errno;
        if (sfd >= 0) close(sfd);
    }
    if (aside[0]) {
        if (!err) {
            if (rm_rf_at(dpfd, aside, 0)) fprintf(stderr, "dav: a replaced item could not be deleted, it is now %s\n", aside);
        } else if (renameat(dpfd, aside, dpfd, dl.leaf))
            fprintf(stderr, "dav: a replaced item could not be put back, it is now %s\n", aside);
    }
    int rc;
    if (err) {
        int nodir = err == ENOENT && (ismove || (isdir_mode(sst.st_mode) && req->depth != 0));
        rc = reply_empty(c, req, nodir ? 409 : fsstatus(err), 0);
    } else
        rc = reply_empty(c, req, dexist ? 204 : 201, 0);
    close(spfd), close(dpfd);
    return rc;
}
static void make_token(char *out, size_t n) {
    snprintf(out, n, "opaquelocktoken:%08x-%04x-%04x-%04x-%04x%08x", arc4random() & 0xffffffffu,
             arc4random() & 0xffffu, arc4random() & 0xffffu, arc4random() & 0xffffu,
             arc4random() & 0xffffu, arc4random() & 0xffffffffu);
}
static int do_lock(Conn *c, Root *r, Req *req, Path *p) {
    char *xml = 0;
    int xlen = 0;
    if (has_body(req)) {
        int st = read_small(c, req, BODY_LIMIT, &xml, &xlen);
        if (st) return reply_empty(c, req, st, 0);
        free(xml);
    }
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        int code = (e == ENOENT || e == ENOTDIR) ? 409 : fsstatus(e);
        return reply_empty(c, req, code, 0);
    }
    if (l.isroot) return reply_empty(c, req, 409, 0);
    int pfd = open_parent(&l);
    if (pfd < 0) { int e = errno; return reply_empty(c, req, fsstatus(e), 0); }
    struct stat st;
    int created = 0, code = 0;
    if (leaf_stat(pfd, &l, &st)) {
        if (errno != ENOENT) code = fsstatus(errno);
        else {
            int fd = openat(pfd, l.leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
            if (fd < 0) code = fsstatus(errno);
            else { close(fd); created = 1; }
        }
    } else if (S_ISLNK(st.st_mode) && check_leaf_link(r, &l)) {
        code = fsstatus(errno);
    }
    close(pfd);
    if (code) return reply_empty(c, req, code, 0);
    char token[96], href[4096], extra[256];
    const char *reuse = 0;
    char ref[96] = {0};
    if (!has_body(req) && req->ifhdr[0]) {
        const char *q = strstr(req->ifhdr, "opaquelocktoken:");
        if (q) {
            const char *e = q;
            while (*e && (isalnum((u8)*e) || *e == '-' || *e == ':' || *e == '.')) e++;
            int n = smaller((int)(e - q), 90);
            memcpy(ref, q, (size_t)n);
            ref[n] = 0;
            if (n) reuse = ref;
        }
    }
    if (reuse) snprintf(token, sizeof token, "%s", reuse);
    else make_token(token, sizeof token);
    if (make_href(r, p, 0, 0, href, sizeof href) < 0) return reply_empty(c, req, 400, 0);
    Buf b = {0};
    bs(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>");
    bs(&b, "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>infinity</D:depth>");
    bs(&b, "<D:owner><D:href>Superfast</D:href></D:owner><D:timeout>Second-3600</D:timeout><D:locktoken><D:href>");
    xml_esc(&b, token);
    bs(&b, "</D:href></D:locktoken><D:lockroot><D:href>");
    xml_esc(&b, href);
    bs(&b, "</D:href></D:lockroot></D:activelock></D:lockdiscovery></D:prop>\n");
    snprintf(extra, sizeof extra, "Content-Type: application/xml; charset=utf-8\r\nTimeout: Second-3600\r\nLock-Token: <%s>\r\n", token);
    int rc = reply_body(c, req, created ? 201 : 200, extra, b.p, b.n);
    free(b.p);
    return rc;
}
static int do_proppatch(Conn *c, Root *r, Req *req, Path *p) {
    char *xml = 0;
    int xlen = 0, st = read_small(c, req, BODY_LIMIT, &xml, &xlen);
    if (st) return reply_empty(c, req, st, 0);
    PropReq pr;
    parse_prop_req(xml, xlen, &pr);
    free(xml);
    Loc l;
    if (resolve_parent(r, p, &l)) {
        int e = errno;
        return reply_empty(c, req, (e == ENOENT || e == ENOTDIR) ? 404 : fsstatus(e), 0);
    }
    char path[PATH_MAX];
    struct stat lst;
    if (follow_leaf(r, &l, path, &lst)) return reply_empty(c, req, fsstatus(errno), 0);
    char href[4096];
    if (make_href(r, p, 0, isdir_mode(lst.st_mode), href, sizeof href) < 0) return reply_empty(c, req, 400, 0);
    Buf b = {0};
    bs(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\" xmlns:M=\"urn:schemas-microsoft-com:\">\n<D:response><D:href>");
    xml_esc(&b, href);
    bs(&b, "</D:href><D:propstat><D:prop>");
    for (int i = 0; i < pr.n; i++) {
        const char *ns = pr.p[i].ns[0] ? pr.p[i].ns : "DAV:";
        prop_empty(&b, ns, pr.p[i].name);
    }
    bs(&b, "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n</D:multistatus>\n");
    if (b.bad) { free(b.p); return reply_empty(c, req, 500, 0); }
    int rc = reply_body(c, req, 207, "Content-Type: application/xml; charset=utf-8\r\n", b.p, b.n);
    free(b.p);
    return rc;
}
static int do_options(Conn *c, Req *req) {
    return reply_empty(c, req, 200,
        "Allow: OPTIONS, PROPFIND, GET, HEAD, PUT, DELETE, MKCOL, MOVE, COPY, LOCK, UNLOCK, PROPPATCH\r\n"
        "DAV: 1, 2\r\nMS-Author-Via: DAV\r\n");
}
static int dispatch(Conn *c, Root *r, Req *req, Path *p) {
    dav_gate();
    int consumes = !strcmp(req->method, "PROPFIND") || !strcmp(req->method, "PUT") ||
                   !strcmp(req->method, "PROPPATCH") || !strcmp(req->method, "LOCK") ||
                   !strcmp(req->method, "MKCOL");
    if (has_body(req) && !consumes) c->keep = 0;
    if (!strcmp(req->method, "OPTIONS")) return do_options(c, req);
    if (!strcmp(req->method, "PROPFIND")) return do_propfind(c, r, req, p);
    if (!strcmp(req->method, "GET")) return do_get(c, req, r, p, 0);
    if (!strcmp(req->method, "HEAD")) return do_get(c, req, r, p, 1);
    if (!strcmp(req->method, "PUT")) return do_put(c, r, req, p);
    if (!strcmp(req->method, "DELETE")) return do_delete(c, r, req, p);
    if (!strcmp(req->method, "MKCOL")) return do_mkcol(c, r, req, p);
    if (!strcmp(req->method, "MOVE")) return do_move_copy(c, r, req, p, 1);
    if (!strcmp(req->method, "COPY")) return do_move_copy(c, r, req, p, 0);
    if (!strcmp(req->method, "LOCK")) return do_lock(c, r, req, p);
    if (!strcmp(req->method, "UNLOCK")) return reply_empty(c, req, 204, 0);
    if (!strcmp(req->method, "PROPPATCH")) return do_proppatch(c, r, req, p);
    return reply_empty(c, req, 501, 0);
}

/* ---- request parsing and connection loop ---- */
static int parse_clen(const char *v, long long *out) {
    if (!*v) return -1;
    unsigned long long n = 0;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        unsigned d = (unsigned)(*p - '0');
        if (n > (0x7fffffffffffffffULL - d) / 10) return -1; // before multiplying: no wraparound
        n = n * 10 + d;
    }
    *out = (long long)n;
    return 0;
}
static int parse_request_line(char *ln, Req *req) {
    char *sp1 = strchr(ln, ' ');
    if (!sp1) return -1;
    *sp1++ = 0;
    char *sp2 = strchr(sp1, ' ');
    if (!sp2) return -1;
    *sp2++ = 0;
    if (!*ln || strlen(ln) >= sizeof req->method || !*sp1 || strlen(sp1) >= sizeof req->target) return -1;
    if (strcmp(sp2, "HTTP/1.1") && strcmp(sp2, "HTTP/1.0")) return -1;
    strcpy(req->method, ln);
    strcpy(req->target, sp1);
    req->minor = sp2[7] == '1' ? 1 : 0;
    return 0;
}
static int parse_header(char *ln, Req *req) {
    char *colon = strchr(ln, ':');
    if (!colon) return -1;
    *colon = 0;
    char *v = colon + 1;
    while (*v == ' ' || *v == '\t') v++;
    size_t vl = strlen(v);
    while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) v[--vl] = 0;
    if (!strcasecmp(ln, "Content-Length")) {
        long long n;
        if (req->has_clen || parse_clen(v, &n)) return -1;
        req->clen = n, req->has_clen = 1;
    } else if (!strcasecmp(ln, "Transfer-Encoding")) {
        if (req->chunked || strcasecmp(v, "chunked")) return -1;
        req->chunked = 1;
    } else if (!strcasecmp(ln, "Connection")) {
        if (has_ci(v, "close")) req->close_conn = 1;
        if (has_ci(v, "keep-alive")) req->keep_conn = 1;
    } else if (!strcasecmp(ln, "User-Agent")) {
        // Windows' WebClient service opens a connection for every request, never uses one again, and with about ten still
        // open refuses the whole drive ("The specified server cannot perform the requested operation") until they end.
        if (!strncasecmp(v, "Microsoft-WebDAV-MiniRedir", 26)) req->close_conn = 1;
    } else if (!strcasecmp(ln, "Depth")) {
        if (!strcmp(v, "0")) req->depth = 0;
        else if (!strcmp(v, "1") || !strcasecmp(v, "infinity")) req->depth = 1;
        else return -1;
    } else if (!strcasecmp(ln, "Destination")) {
        if (strlen(v) >= sizeof req->dest) return -1;
        strcpy(req->dest, v);
        req->has_dest = 1;
    } else if (!strcasecmp(ln, "Overwrite")) {
        if (!strcasecmp(v, "F")) req->overwrite = 0;
        else if (!strcasecmp(v, "T")) req->overwrite = 1;
        else return -1;
    } else if (!strcasecmp(ln, "Range")) {
        if (strlen(v) < sizeof req->range) strcpy(req->range, v);
    } else if (!strcasecmp(ln, "Expect")) {
        if (has_ci(v, "100-continue")) req->expect = 1;
    } else if (!strcasecmp(ln, "If")) {
        if (strlen(v) < sizeof req->ifhdr) strcpy(req->ifhdr, v);
    } else if (!strcasecmp(ln, "If-None-Match")) {
        if (!*v || req->if_none[0] || strlen(v) >= sizeof req->if_none) return -1;
        strcpy(req->if_none, v);
    } else if (!strcasecmp(ln, "If-Modified-Since")) {
        if (strlen(v) < sizeof req->if_mod) strcpy(req->if_mod, v);
    } else if (!strcasecmp(ln, "If-Match")) {
        if (!*v || req->if_match[0] || strlen(v) >= sizeof req->if_match) return -1;
        strcpy(req->if_match, v);
    } else if (!strcasecmp(ln, "Content-Type")) {
        if (strlen(v) < sizeof req->ctype) strcpy(req->ctype, v);
    }
    return 0;
}
/* SHARE is one folder, or several ':'-separated folders with optional 'Name=' each.
 * One valid folder is served at '/' exactly as before. Several are served under a
 * virtual root listing one folder per share. Names clash case-insensitively (and
 * with the reserved _drop staging folder): later ones gain ' 2', ' 3', ... */
typedef DavShares Shares;
static int tidy_name(char *s) {
    char *t = s;
    while (*t == ' ' || *t == '\t') t++;
    if (t != s) memmove(s, t, strlen(t) + 1);
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '.')) s[--n] = 0;
    if (!n || !strcmp(s, ".") || !strcmp(s, "..")) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\') return 0;
    }
    return 1;
}
static int name_taken(Shares *sh, int upto, const char *cand) {
    if (!strcasecmp(cand, "_drop") || !strcasecmp(cand, "_out") || !strcasecmp(cand, "_mac")) return 1;
    for (int i = 0; i < upto; i++)
        if (!strcasecmp(sh->share[i].vname, cand)) return 1;
    return 0;
}
static void unique_name(Shares *sh, int idx, const char *cand) {
    for (int k = 1;; k++) {
        char suf[16] = {0}, trial[NAME_MAX + 1];
        if (k > 1) snprintf(suf, sizeof suf, " %d", k);
        size_t keep = strlen(cand), room = NAME_MAX - strlen(suf);
        if (keep > room) keep = room;
        while (keep && (cand[keep - 1] == ' ' || cand[keep - 1] == '.')) keep--;
        if (!keep) memcpy(trial, "share", 5), keep = 5;
        else memcpy(trial, cand, keep);
        strcpy(trial + keep, suf);
        if (!name_taken(sh, idx, trial)) {
            strcpy(sh->share[idx].vname, trial);
            return;
        }
    }
}
static void share_candidate(Shares *sh, int idx, const char *want) {
    char cand[NAME_MAX + 1] = {0};
    if (want && *want) {
        strncpy(cand, want, NAME_MAX);
        cand[NAME_MAX] = 0;
    }
    if (!tidy_name(cand)) {
        const char *slash = strrchr(sh->share[idx].root, '/');
        const char *base = slash && slash[1] ? slash + 1 : "share";
        memset(cand, 0, sizeof cand);
        strncpy(cand, base, NAME_MAX);
        cand[NAME_MAX] = 0;
        if (!tidy_name(cand)) strcpy(cand, "share");
    }
    unique_name(sh, idx, cand);
}
int dav_shares_list(const char *spec, Shares *sh) {
    memset(sh, 0, sizeof *sh);
    if (!spec || !*spec) return 0;
    char *copy = strdup(spec);
    if (!copy) return 0;
    int index = -1;
    char want[DAV_MAX][NAME_MAX + 1];
    memset(want, 0, sizeof want);
    for (char *tok = copy, *next; tok; tok = next) {
        next = strchr(tok, ':');
        if (next) *next++ = 0;
        index++;
        while (*tok == ' ' || *tok == '\t') tok++;
        size_t tl = strlen(tok);
        while (tl && (tok[tl - 1] == ' ' || tok[tl - 1] == '\t')) tok[--tl] = 0;
        if (!*tok) continue;
        char *path = tok, *name = 0;
        char *eq = strchr(tok, '='), *slash = strchr(tok, '/');
        if (eq && (!slash || eq < slash)) {
            *eq = 0, name = tok, path = eq + 1;
        }
        while (*path == ' ' || *path == '\t') path++;
        size_t pl = strlen(path);
        while (pl && (path[pl - 1] == ' ' || path[pl - 1] == '\t')) path[--pl] = 0;
        if (!*path) continue;
        if (sh->n >= DAV_MAX) break;
        char rp[PATH_MAX];
        if (!realpath(path, rp)) continue;
        struct stat st;
        if (stat(rp, &st) || !S_ISDIR(st.st_mode)) continue;
        sh->share[sh->n].index = index;
        strcpy(sh->share[sh->n].root, rp);
        if (name) {
            strncpy(want[sh->n], name, NAME_MAX);
            want[sh->n][NAME_MAX] = 0;
        }
        sh->n++;
    }
    free(copy);
    for (int i = 0; i < sh->n; i++)
        share_candidate(sh, i, want[i]);
    return sh->n;
}
static int virt_propfind(Conn *c, Shares *sh, Req *req) {
    char *xml = 0;
    int xlen = 0;
    int st = read_small(c, req, BODY_LIMIT, &xml, &xlen);
    if (st) return reply_empty(c, req, st, 0);
    PropReq pr;
    if (!xlen) pr.all = 1, pr.n = 0, pr.propname = 0;
    else parse_prop_req(xml, xlen, &pr);
    free(xml);
    struct stat rst;
    if (stat("/", &rst) && stat(sh->share[0].root, &rst)) return reply_empty(c, req, 500, 0);
    Buf b = {0};
    bs(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\" xmlns:M=\"urn:schemas-microsoft-com:\">\n");
    add_propfind_response(&b, aliased ? "/_mac/" : "/", "", &rst, 1, &pr);
    if (req->depth != 0) {
        Path empty;
        memset(&empty, 0, sizeof empty);
        for (int i = 0; i < sh->n; i++) {
            struct stat st2;
            if (stat(sh->share[i].root, &st2)) continue;
            char href[4096];
            if (make_href(&sh->share[i], &empty, 0, 1, href, sizeof href) < 0) continue;
            add_propfind_response(&b, href, sh->share[i].vname, &st2, 1, &pr);
        }
    }
    bs(&b, "</D:multistatus>\n");
    if (b.bad) { free(b.p); return reply_empty(c, req, 500, 0); }
    int rc = reply_body(c, req, 207, "Content-Type: application/xml; charset=utf-8\r\n", b.p, b.n);
    free(b.p);
    return rc;
}
static int virt_get(Conn *c, Shares *sh, Req *req, int head) {
    if (has_body(req) && !req->body_read) c->keep = 0;
    Buf b = {0};
    bs(&b, "<!doctype html><html><head><meta charset=\"utf-8\"><title>Superfast</title></head><body><h1>/</h1><ul>");
    Path empty;
    memset(&empty, 0, sizeof empty);
    for (int i = 0; i < sh->n; i++) {
        char href[4096];
        if (make_href(&sh->share[i], &empty, 0, 1, href, sizeof href) < 0) continue;
        bs(&b, "<li><a href=\"");
        xml_esc(&b, href);
        bs(&b, "\">");
        xml_esc(&b, sh->share[i].vname);
        bs(&b, "</a></li>");
    }
    bs(&b, "</ul></body></html>\n");
    if (b.bad) { free(b.p); return reply_empty(c, req, 500, 0); }
    int rc = respond(c, 200, "Content-Type: text/html; charset=utf-8\r\n", b.p, b.n, head);
    free(b.p);
    return rc;
}
static void serve_connection(int fd, const char *rootarg) {
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    struct timeval tv = {60, 0}; // a stalled guest cannot pin this thread and fd forever
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    unsigned long long gen = 0;
    Shares shares;
    int shared = dav_shares_list(rootarg, &shares);
    if (shared == 1) shares.share[0].vname[0] = 0;
    Root stage;
    memset(&stage, 0, sizeof stage);
    const char *root = drop_root();
    int staged = root && realpath(root, stage.root);
    Conn c;
    memset(&c, 0, sizeof c);
    c.fd = fd;
    char ln[8192];
    for (;;) {
        int n = line(&c, ln, sizeof ln);
        if (n < 0) break;
        if (!n) continue;
        Req req;
        memset(&req, 0, sizeof req);
        req.depth = 1, req.overwrite = 1;
        if (parse_request_line(ln, &req)) {
            c.keep = 0;
            send_head(&c, 400, 0, 0);
            break;
        }
        int bad = 0, headers = 0;
        for (;;) {
            int m = line(&c, ln, sizeof ln);
            if (m < 0) { bad = 1; break; }
            if (!m) break;
            if (++headers > 256 || parse_header(ln, &req)) { bad = 1; break; }
        }
        if (req.chunked && req.has_clen) bad = 1;
        if (bad) {
            c.keep = 0;
            send_head(&c, 400, 0, 0);
            break;
        }
        // A pooled socket can wait across edits. Snapshot only after reading headers.
        if (!rootarg) {
            char *spec = shares_snapshot(&gen);
            if (spec) {
                shared = dav_shares_list(spec, &shares);
                free(spec);
                if (shared == 1) shares.share[0].vname[0] = 0;
            } else if (!gen) break;
        }
        c.keep = req.minor >= 1 ? !req.close_conn : req.keep_conn;
        Path p;
        memset(&p, 0, sizeof p);
        aliased = 0;
        if (!strcmp(req.target, "*")) p.n = 0;
        else {
            int ps = parse_path(req.target, &p);
            aliased = p.alias;
            if (ps) {
                int rc = reply_empty(&c, &req, ps, 0);
                if (rc < 0 || !c.keep) break;
                continue;
            }
        }
        int drop = p.n && !strcasecmp(p.part[0], "_drop");
        int rc;
        if (p.n && !strcasecmp(p.part[0], "_out")) { // _out is reserved for uploads, as _drop is for staging: a real top-level _out in a single share is shadowed
            Root upload = {.vname = "_out"};
            Path sub;
            path_tail(&p, 1, &sub);
            if (!staged || snprintf(upload.root, sizeof upload.root, "%s/_out", stage.root) >= sizeof upload.root)
                rc = reply_empty(&c, &req, 404, 0);
            else if (!sub.n || strlen(sub.part[0]) != 8 || strspn(sub.part[0], "0123456789abcdef") != 8 ||
                     (strcmp(req.method, "MKCOL") && (sub.n == 1 || strcmp(req.method, "PUT"))))
                rc = reply_empty(&c, &req, 403, 0);
            else {
                char id[9];
                memcpy(id, sub.part[0], 9);
                if (!drop_out_begin(id)) rc = reply_empty(&c, &req, 403, 0); // claimed or discarded: no more writes
                else {
                    memcpy(c.out, id, 9);
                    rc = dispatch(&c, &upload, &req, &sub);
                    out_done(&c); // it broke off without an answer
                }
            }
        } else if (drop || !shared) {
            // Preserve the full URL for DAV hrefs. Only discovery and reads are allowed.
            if (!staged || (!drop && p.n))
                rc = reply_empty(&c, &req, 404, 0);
            else if (strcmp(req.method, "OPTIONS") && strcmp(req.method, "GET") &&
                     strcmp(req.method, "HEAD") && strcmp(req.method, "PROPFIND"))
                rc = reply_empty(&c, &req, 403, 0);
            else {
                if (drop) p.part[0] = "_drop";
                rc = dispatch(&c, &stage, &req, &p);
            }
        } else if (shares.n == 1)
            rc = dispatch(&c, &shares.share[0], &req, &p);
        else if (!p.n) { // the virtual multi-share root: list shares, never write through it
            if (!strcmp(req.method, "OPTIONS")) rc = do_options(&c, &req);
            else if (!strcmp(req.method, "PROPFIND")) rc = virt_propfind(&c, &shares, &req);
            else if (!strcmp(req.method, "GET")) rc = virt_get(&c, &shares, &req, 0);
            else if (!strcmp(req.method, "HEAD")) rc = virt_get(&c, &shares, &req, 1);
            else if (!strcmp(req.method, "UNLOCK")) rc = reply_empty(&c, &req, 204, 0);
            else if (!strcmp(req.method, "PUT") || !strcmp(req.method, "MKCOL")) rc = reply_empty(&c, &req, 405, 0);
            else if (!strcmp(req.method, "LOCK")) rc = reply_empty(&c, &req, 409, 0);
            else if (!strcmp(req.method, "MOVE") || !strcmp(req.method, "COPY") ||
                     !strcmp(req.method, "DELETE") || !strcmp(req.method, "PROPPATCH"))
                rc = reply_empty(&c, &req, 403, 0);
            else rc = reply_empty(&c, &req, 501, 0);
        } else {
            int idx = -1;
            for (int i = 0; i < shares.n; i++)
                if (!strcasecmp(shares.share[i].vname, p.part[0])) idx = i;
            if (idx < 0)
                rc = reply_empty(&c, &req, 404, 0);
            else {
                Path sub;
                path_tail(&p, 1, &sub);
                rc = dispatch(&c, &shares.share[idx], &req, &sub);
            }
        }
        if (rc < 0 || !c.keep) break;
    }
    close(fd);
}
typedef struct { int fd; char *root; } DavArg;
static int dav_active;
static void *dav_run(void *arg) {
    DavArg *a = arg;
    serve_connection(a->fd, a->root);
    __atomic_sub_fetch(&dav_active, 1, __ATOMIC_SEQ_CST);
    free(a->root);
    free(a);
    return 0;
}
void dav_serve(int fd, const char *root) {
    serve_connection(fd, root);
}
void dav_start(int fd, const char *root) {
    DavArg *a = malloc(sizeof *a);
    if (!a || (root && !(a->root = strdup(root)))) { free(a); close(fd); return; }
    if (!root) a->root = NULL;
    a->fd = fd;
    if (__atomic_add_fetch(&dav_active, 1, __ATOMIC_SEQ_CST) > 16) { // bounded workers: no thread-per-flow flood
        __atomic_sub_fetch(&dav_active, 1, __ATOMIC_SEQ_CST);
        free(a->root), free(a), close(fd);
        return;
    }
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 8 << 20); // the default 512 KiB is too small for deep trees
    if (pthread_create(&th, &at, dav_run, a)) {
        pthread_attr_destroy(&at);
        __atomic_sub_fetch(&dav_active, 1, __ATOMIC_SEQ_CST);
        free(a->root), free(a), close(fd);
        return;
    }
    pthread_attr_destroy(&at);
}
