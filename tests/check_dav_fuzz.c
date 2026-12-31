// SPDX-License-Identifier: GPL-3.0-only
// make build/check_dav_fuzz && build/check_dav_fuzz
// Fixed-seed mutation fuzz loop for the WebDAV request parser and handlers.
#include "../src/dav.h"
#include "../src/drop.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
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

#ifndef SEED
#define SEED 0x5eedd4a71c3f9b21ULL
#endif
#ifndef FUZZ_SECONDS
#define FUZZ_SECONDS 10
#endif
#define MAX_REQ 24000
#define MAX_RESP (2 << 20)
#define ROUND 128

static uint64_t rng = SEED;
static unsigned rnd(unsigned n) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return (unsigned)((rng * 0x2545F4914F6CDD1DULL) >> 32) % (n ? n : 1);
}

typedef struct { char *p; size_t n, cap; } Buf;
static void need(Buf *b, size_t k) {
    if (b->n + k + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 256;
    while (c < b->n + k + 1) c *= 2;
    char *q = realloc(b->p, c);
    if (!q) { perror("realloc"); exit(1); }
    b->p = q, b->cap = c;
}
static void put(Buf *b, const void *p, size_t n) {
    need(b, n);
    memcpy(b->p + b->n, p, n), b->n += n, b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void putf(Buf *b, const char *fmt, ...) {
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (n > 0) put(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1);
}
static void bchar(Buf *b, unsigned char c) { put(b, &c, 1); }

static const char *dict[] = {
    "../", "..", "/", "//", "%2e", "%2e%2e", "%2E%2E", "%2f", "%2F", "%5c", "%00", "%23",
    "%3f", "%20", "%25", ".", "...", "\\", ":", "\"", "'", "<", ">", "&", "<!--", "-->",
    "<?", "?>", "xmlns", "xmlns:D=\"DAV:\"", "D:propfind", "D:prop", "D:displayname",
    "D:allprop", "D:propname", "bytes=", "-", ",", "999999999999999999999999",
    "-9223372036854775808", "9223372036854775807", "0", "1", "chunked", "100-continue",
    "_drop", "outside", "secret", "HTTP/1.1", "Depth: 1\r\n", "Range: bytes=0-\r\n",
    "Content-Length: 1\r\n", "Transfer-Encoding: chunked\r\n", "Destination: /../outside/x\r\n",
    "PROPFIND", "GET", "PUT", "LOCK", "MOVE", " ", "\r\n", "\r\n\r\n", "\t"
};
#define NDICT (sizeof dict / sizeof dict[0])

static const char *plain_paths[] = {
    "/", "/file.txt", "/dir", "/dir/", "/dir/child.txt", "/missing/x", "/new.txt",
    "/escape", "/absescape", "/outdir", "/outdir/secret", "/outdir/new.txt", "/inside",
    "/safe", "/safe/link", "/mv", "/mv/a/b", "/mv/a/b/link", "/mv/inside-host.txt",
    "/_drop/x", "/dir/../file.txt", "/dir/../outside/secret", "/../outside/secret",
    "/../../outside/secret", "/%2e%2e/outside/secret", "/%2e%2e%2foutside%2fsecret",
    "/dir/%2e%2e/%2e%2e/outside/secret", "/..%2foutside%2fsecret", "/.%2e/outside/secret",
    "/%252e%252e/outside/secret", "//../outside/secret", "/..\\outside\\secret",
    "/%00", "/%", "/%zz", "/%2", "/dir/%00", "/dir/%2f", "/dir//child.txt",
    "/./file.txt", "/.../file.txt", "/dir/./../file.txt", "/%2E%2E/outside/owned",
    "/dir/child.txt?x=../outside/secret", "/dir/child.txt#frag"
};
#define NPLAIN (sizeof plain_paths / sizeof plain_paths[0])

static const char *trav_tokens[] = {
    "../", "..%2f", "%2e%2e/", "%2E%2E%2F", ".%2e/", "%2e./", "%252e%252e/", "..%5c",
    "..//", "%2e%2e%2f%2e%2e%2f", ".././", "./", "/../", "/%2e%2e/", "..;/"
};
#define NTRAV (sizeof trav_tokens / sizeof trav_tokens[0])

static void gen_path(Buf *b, int prefix_ok) {
    unsigned k = rnd(12);
    if (k < 4) {
        puts_(b, plain_paths[rnd((unsigned)NPLAIN)]);
    } else if (k < 9) {
        if (prefix_ok && rnd(5) == 0)
            puts_(b, rnd(2) ? "https://10.0.2.2" : "http://10.0.2.2");
        if (b->n == 0 || b->p[b->n - 1] != '/') bchar(b, '/');
        unsigned nt = 1 + rnd(4);
        for (unsigned i = 0; i < nt; i++) puts_(b, trav_tokens[rnd((unsigned)NTRAV)]);
        const char *tgt[] = {"outside/secret", "outside/owned.txt", "outside/new.txt",
                             "outside", "outside/sub/x", "secret", "file.txt", "dir/child.txt"};
        puts_(b, tgt[rnd(sizeof tgt / sizeof tgt[0])]);
    } else if (k < 10) {
        const char *s = plain_paths[rnd((unsigned)NPLAIN)];
        bchar(b, '/');
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            if (*p == '/' || rnd(3)) bchar(b, *p);
            else putf(b, "%%%02x", *p);
        }
    } else if (k < 11) {
        bchar(b, '/');
        unsigned n = 1 + rnd(rnd(2) ? 40 : 500);
        for (unsigned i = 0; i < n; i++) {
            if (rnd(4) == 0) puts_(b, rnd(2) ? ".." : "."), bchar(b, '/');
            else if (rnd(3) == 0) puts_(b, "%2e%2e/");
            else puts_(b, "a/");
        }
        puts_(b, "file.txt");
    } else {
        if (rnd(5) != 0) bchar(b, '/');
        unsigned n = 1 + rnd(40);
        for (unsigned i = 0; i < n; i++) {
            const char *s = dict[rnd((unsigned)NDICT)];
            unsigned c = rnd(4) == 0 ? rnd(256) : (unsigned char)s[rnd((unsigned)strlen(s))];
            if (!c) c = 'x';
            bchar(b, (unsigned char)c);
        }
    }
}

static const char *ranges[] = {
    "bytes=0-0", "bytes=0-4", "bytes=5-", "bytes=-5", "bytes=0-999999",
    "bytes=999999999999999999999-", "bytes=-999999999999999999999", "bytes=5-3",
    "bytes=", "bytes=-", "bytes=0-1,2-3", "bytes=+1-2", "bytes= 1-2", "bytes=0x10-20",
    "bytes=--1", "bytes=-0", "bytes=0-", "bytes=9223372036854775807-", "items 0-1",
    "bytes=00000000000000000000000000001-2"
};
#define NRANGES (sizeof ranges / sizeof ranges[0])

static void gen_range(Buf *b) {
    if (rnd(5)) {
        puts_(b, ranges[rnd((unsigned)NRANGES)]);
    } else {
        puts_(b, "bytes=");
        unsigned n = rnd(12);
        for (unsigned i = 0; i < n; i++) bchar(b, (unsigned char)"0123456789-,+x "[rnd(14)]);
    }
}

static const char *xmls[] = {
    "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:allprop/></D:propfind>",
    "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:propname/></D:propfind>",
    "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\" xmlns:M=\"urn:schemas-microsoft-com:\">"
    "<D:prop><D:displayname/><D:resourcetype/><D:getetag/><M:Win32FileAttributes/>"
    "<D:nosuch/><M:Win32CreationTime/></D:prop></D:propfind>",
    "<D:propfind xmlns:D=\"DAV:\"><D:prop><!--c--><D:getcontentlength/><?pi x?>"
    "<D:getlastmodified/></D:prop></D:propfind>",
    "<D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/></D:lockscope>"
    "<D:locktype><D:write/></D:locktype><D:owner>me</D:owner></D:lockinfo>"
};
#define NXML (sizeof xmls / sizeof xmls[0])

static void havoc(Buf *b, unsigned ops) {
    if (!b->n) puts_(b, "x");
    for (unsigned k = 0; k < ops; k++) {
        unsigned pos = rnd((unsigned)b->n + 1);
        unsigned op = rnd(10);
        if (op == 0) {
            b->p[rnd((unsigned)b->n)] ^= (char)(1u << rnd(8));
        } else if (op == 1 && b->n < MAX_REQ) {
            need(b, 1);
            memmove(b->p + pos + 1, b->p + pos, b->n - pos);
            b->p[pos] = (char)rnd(256), b->n++, b->p[b->n] = 0;
        } else if (op == 2 && b->n > 4) {
            pos = rnd((unsigned)b->n);
            size_t dn = 1 + rnd((unsigned)(b->n - pos < 16 ? b->n - pos : 16));
            memmove(b->p + pos, b->p + pos + dn, b->n - pos - dn);
            b->n -= dn, b->p[b->n] = 0;
        } else if (op == 3 && b->n && b->n < MAX_REQ / 2) {
            pos = rnd((unsigned)b->n);
            size_t sn = 1 + rnd((unsigned)(b->n - pos < 32 ? b->n - pos : 32));
            need(b, sn);
            memmove(b->p + pos + sn, b->p + pos, b->n - pos);
            memcpy(b->p + pos, b->p + pos + sn, sn);
            b->n += sn, b->p[b->n] = 0;
        } else if (op == 4 || op == 5) {
            const char *s = dict[rnd((unsigned)NDICT)];
            size_t sl = strlen(s);
            if (op == 5 && sl < b->n) pos = rnd((unsigned)(b->n - sl));
            else if (b->n + sl > MAX_REQ) continue;
            if (op == 4) {
                need(b, sl);
                memmove(b->p + pos + sl, b->p + pos, b->n - pos);
                memcpy(b->p + pos, s, sl), b->n += sl, b->p[b->n] = 0;
            } else if (pos + sl <= b->n) {
                memcpy(b->p + pos, s, sl);
            }
        } else if (op == 6 && b->n > 1) {
            unsigned p2 = rnd((unsigned)b->n);
            char t = b->p[pos], c = b->p[p2];
            b->p[pos] = c, b->p[p2] = t;
        } else if (op == 7 && b->n + 3 < MAX_REQ) {
            need(b, 3);
            memmove(b->p + pos + 3, b->p + pos, b->n - pos);
            b->p[pos] = '%';
            b->p[pos + 1] = "0123456789abcdef"[rnd(16)];
            b->p[pos + 2] = "0123456789abcdef"[rnd(16)];
            b->n += 3, b->p[b->n] = 0;
        } else if (op == 8 && b->n + 64 < MAX_REQ) {
            const char *reps = "/.<>A0% \r\n";
            unsigned char c = (unsigned char)reps[rnd(10)];
            size_t rn = 1 + rnd(64);
            need(b, rn);
            memmove(b->p + pos + rn, b->p + pos, b->n - pos);
            memset(b->p + pos, c, rn), b->n += rn, b->p[b->n] = 0;
        }
    }
}

static void gen_xml(Buf *out) {
    unsigned k = rnd(10);
    if (k < 6) {
        Buf x = {0};
        puts_(&x, xmls[rnd((unsigned)NXML)]);
        if (rnd(2)) havoc(&x, 1 + rnd(8));
        put(out, x.p, x.n);
        free(x.p);
    } else if (k < 8) {
        puts_(out, "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\">");
        if (rnd(2)) puts_(out, "<!--");
        puts_(out, "<D:prop>");
        unsigned n = 1 + rnd(30);
        for (unsigned i = 0; i < n; i++) {
            const char *tags[] = {"<D:displayname/>", "<D:resourcetype>", "</D:resourcetype>",
                                  "<x:y xmlns:x=\"u\">", "</x:y>", "<a>", "</a>", "<?pi?>",
                                  "<!--", "-->", "<>", "</>", "<D:allprop/>", "<D:propname/>",
                                  "xmlns:q=\"urn:q\""};
            puts_(out, tags[rnd(sizeof tags / sizeof tags[0])]);
        }
        puts_(out, "</D:prop></D:propfind>");
        if (rnd(2)) havoc(out, 1 + rnd(6));
    } else if (k < 9) {
        puts_(out, "<D:propfind xmlns:D=\"DAV:\"><D:prop>");
        unsigned n = 1 + rnd(1800);
        for (unsigned i = 0; i < n && out->n < MAX_REQ - 200; i++) puts_(out, "<a>");
        puts_(out, "<D:displayname/></D:prop></D:propfind>");
    } else {
        unsigned n = 1 + rnd(1024);
        for (unsigned i = 0; i < n; i++) bchar(out, (unsigned char)rnd(256));
    }
}

static void emit_request(Buf *out, unsigned long it) {
    static const char *methods[] = {"PROPFIND", "GET", "PUT", "LOCK", "MOVE", "COPY",
                                    "DELETE", "MKCOL", "HEAD", "UNLOCK", "PROPPATCH", "OPTIONS"};
    const char *method;
    if (rnd(8)) {
        static const char *five[] = {"PROPFIND", "GET", "PUT", "LOCK", "MOVE"};
        method = five[it % 5];
    } else {
        method = methods[rnd(sizeof methods / sizeof methods[0])];
    }
    Buf path = {0}, body = {0};
    gen_path(&path, 1);
    if (!strcmp(method, "PROPFIND")) {
        if (rnd(5)) gen_xml(&body);
    } else if (!strcmp(method, "LOCK")) {
        if (rnd(3) != 0) {
            puts_(&body, xmls[rnd((unsigned)NXML)]);
            if (rnd(3) == 0) havoc(&body, 1 + rnd(6));
        }
    } else if (!strcmp(method, "PUT") || !strcmp(method, "PROPPATCH")) {
        if (rnd(4) != 0) {
            unsigned n = 1 + rnd(256);
            for (unsigned i = 0; i < n; i++) bchar(&body, (unsigned char)(rnd(3) ? 'a' + rnd(26) : rnd(256)));
        }
    }
    putf(out, "%s ", method);
    if (rnd(40) == 0) puts_(out, "*");
    else put(out, path.p, path.n);
    putf(out, " %s\r\nHost: 10.0.2.2\r\n", rnd(6) == 0 ? "HTTP/1.0" : "HTTP/1.1");
    if (!strcmp(method, "PROPFIND")) {
        if (rnd(5)) puts_(out, rnd(2) ? "Depth: 1\r\n" : "Depth: 0\r\n");
        if (rnd(20) == 0) puts_(out, "Depth: infinity\r\n");
    }
    if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) {
        if (rnd(2)) {
            puts_(out, "Range: ");
            gen_range(out);
            puts_(out, "\r\n");
        }
    }
    if (!strcmp(method, "MOVE") || !strcmp(method, "COPY")) {
        if (rnd(12) == 0) puts_(out, "Destination: \r\n");
        else {
            puts_(out, "Destination: ");
            if (rnd(4) == 0) puts_(out, rnd(2) ? "http://10.0.2.2" : "https://10.0.2.2");
            gen_path(out, 0);
            puts_(out, "\r\n");
        }
        if (rnd(2)) puts_(out, rnd(2) ? "Overwrite: T\r\n" : "Overwrite: F\r\n");
    }
    if (!strcmp(method, "LOCK") && rnd(2)) {
        puts_(out, "If: (<opaquelocktoken:");
        for (int i = 0; i < (int)rnd(24); i++) bchar(out, (unsigned char)('a' + rnd(26)));
        puts_(out, ">)\r\n");
    }
    if (rnd(4) == 0) puts_(out, "Expect: 100-continue\r\n");
    if (rnd(5) == 0) puts_(out, rnd(2) ? "Connection: close\r\n" : "Connection: keep-alive\r\n");
    if (rnd(8) == 0) puts_(out, "Content-Type: application/xml\r\n");
    if (rnd(10) == 0) {
        puts_(out, "X-Fuzz: ");
        unsigned n = rnd(80);
        for (unsigned i = 0; i < n; i++) bchar(out, (unsigned char)dict[rnd((unsigned)NDICT)][0]);
        puts_(out, "\r\n");
    }
    int chunked = rnd(8) == 0;
    if (chunked) {
        puts_(out, "Transfer-Encoding: chunked\r\n");
    } else if (body.n || rnd(2)) {
        unsigned ck = rnd(12);
        if (ck < 6) putf(out, "Content-Length: %zu\r\n", body.n);
        else if (ck < 8) puts_(out, "Content-Length: 0\r\n");
        else if (ck == 8) puts_(out, "Content-Length: 999999999999999999999\r\n");
        else if (ck == 9) puts_(out, "Content-Length: +1\r\n");
        else if (ck == 10) puts_(out, "Content-Length: 1\r\nContent-Length: 1\r\n");
        else puts_(out, "Content-Length: 1x\r\n");
    }
    if (rnd(120) == 0) {
        puts_(out, "X-Long: ");
        unsigned n = 7000 + rnd(1500);
        for (unsigned i = 0; i < n; i++) bchar(out, (unsigned char)('a' + rnd(26)));
        puts_(out, "\r\n");
    }
    if (rnd(20) == 0) puts_(out, "Transfer-Encoding: chunked\r\n");
    puts_(out, "\r\n");
    if (chunked) {
        if (body.n && rnd(4)) {
            size_t off = 0;
            while (off < body.n && rnd(5)) {
                size_t n = 1 + rnd((unsigned)(body.n - off));
                if (n > 64) n = 64;
                putf(out, "%zx\r\n", n);
                put(out, body.p + off, n);
                puts_(out, "\r\n");
                off += n;
            }
            puts_(out, "0\r\n\r\n");
        } else {
            const char *badchunk[] = {"0\r\n\r\n", "1\r\na\r\n0\r\n\r\n", "-1\r\n", "zz\r\n",
                                      "ffffffffffffffff\r\n", "1;ext=1\r\na\r\n0\r\nX: y\r\n\r\n",
                                      "1\r\na0\r\n\r\n", "0\r\nX: y\r\n\r\n"};
            puts_(out, badchunk[rnd(sizeof badchunk / sizeof badchunk[0])]);
        }
    } else if (body.n) {
        put(out, body.p, body.n);
    }
    if (rnd(6) == 0 && out->n < MAX_REQ / 2) {
        static const char *second[] = {
            "GET /file.txt HTTP/1.1\r\nHost: x\r\nRange: bytes=0-1\r\n\r\n",
            "PROPFIND / HTTP/1.1\r\nHost: x\r\nDepth: 0\r\nContent-Length: 0\r\n\r\n",
            "PUT /next.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\nhi",
            "MOVE /dir/child.txt HTTP/1.1\r\nHost: x\r\nDestination: /moved.txt\r\n\r\n"
        };
        puts_(out, second[rnd(sizeof second / sizeof second[0])]);
    }
    free(body.p);
    free(path.p);
    if (rnd(4) == 0) havoc(out, 1 + rnd(6));
    if (out->n > MAX_REQ) out->n = MAX_REQ, out->p[out->n] = 0;
}

/* ---- outside-share snapshot and baseline tree ---- */
static void snap_add(Buf *s, const void *p, size_t n) {
    need(s, n);
    memcpy(s->p + s->n, p, n), s->n += n, s->p[s->n] = 0;
}
static int cmp_name(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}
static void snap_walk(Buf *s, const char *path, const char *skip) {
    if (!strcmp(path, skip)) return;
    struct stat st;
    if (lstat(path, &st)) return;
    snap_add(s, path, strlen(path));
    char m = S_ISDIR(st.st_mode) ? 'd' : S_ISREG(st.st_mode) ? 'f' : S_ISLNK(st.st_mode) ? 'l' : '?';
    snap_add(s, &m, 1);
    long long sz = (long long)st.st_size, mt = (long long)st.st_mtime;
    snap_add(s, &sz, sizeof sz);
    snap_add(s, &mt, sizeof mt);
    if (S_ISLNK(st.st_mode)) {
        char tgt[4096];
        ssize_t n = readlink(path, tgt, sizeof tgt);
        if (n > 0) snap_add(s, tgt, (size_t)n);
    } else if (S_ISREG(st.st_mode)) {
        int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            unsigned char buf[4096];
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0) snap_add(s, buf, (size_t)n);
            close(fd);
        }
    } else if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return;
        char **names = 0;
        size_t nn = 0, cap = 0;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (nn == cap) {
                cap = cap ? cap * 2 : 16;
                names = realloc(names, cap * sizeof *names);
                if (!names) { perror("realloc"); exit(1); }
            }
            names[nn++] = strdup(e->d_name);
        }
        closedir(d);
        qsort(names, nn, sizeof *names, cmp_name);
        for (size_t i = 0; i < nn; i++) {
            char child[4096];
            snprintf(child, sizeof child, "%s/%s", path, names[i]);
            snap_walk(s, child, skip);
            free(names[i]);
        }
        free(names);
    }
}
static void snapshot(Buf *s, const char *base, const char *share) {
    memset(s, 0, sizeof *s);
    snap_walk(s, base, share);
}
static void write_file(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f || fputs(data, f) < 0 || fclose(f)) { perror(path); exit(1); }
}
static void rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char child[4096];
                snprintf(child, sizeof child, "%s/%s", path, e->d_name);
                rm_tree(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}
static void populate(const char *root, const char *outside) {
    char p[4096];
    if (mkdir(root, 0777) && errno == EEXIST) {
        DIR *d = opendir(root);
        if (!d) { perror(root); exit(1); }
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[4096];
            snprintf(child, sizeof child, "%s/%s", root, e->d_name);
            rm_tree(child);
        }
        closedir(d);
    } else if (errno && errno != EEXIST) {
        perror(root);
        exit(1);
    }
    snprintf(p, sizeof p, "%s/file.txt", root);
    write_file(p, "hello");
    snprintf(p, sizeof p, "%s/dir", root);
    if (mkdir(p, 0777)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/dir/child.txt", root);
    write_file(p, "child");
    snprintf(p, sizeof p, "%s/escape", root);
    if (symlink("../outside/secret", p)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/absescape", root);
    char target[4096];
    snprintf(target, sizeof target, "%s/secret", outside);
    if (symlink(target, p)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/outdir", root);
    if (symlink("../outside", p)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/inside", root);
    if (symlink("file.txt", p)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/safe", root);
    if (mkdir(p, 0777)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/safe/file.txt", root);
    write_file(p, "safe");
    snprintf(p, sizeof p, "%s/safe/link", root);
    if (symlink("file.txt", p)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/mv", root);
    if (mkdir(p, 0777)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/mv/inside-host.txt", root);
    write_file(p, "stay");
    snprintf(p, sizeof p, "%s/mv/a", root);
    if (mkdir(p, 0777)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/mv/a/b", root);
    if (mkdir(p, 0777)) { perror(p); exit(1); }
    snprintf(p, sizeof p, "%s/mv/a/b/link", root);
    if (symlink("../../inside-host.txt", p)) { perror(p); exit(1); }
}

/* ---- symlink escape invariant ---- */
static int inside(const char *root, const char *p) {
    size_t n = strlen(root);
    while (n > 1 && root[n - 1] == '/') n--;
    if (n == 1 && root[0] == '/') return 1;
    return !strncmp(p, root, n) && (p[n] == 0 || p[n] == '/');
}
static void norm_abs(const char *in, char *out, size_t cap) {
    char tmp[4096], *part[256], *save = 0;
    snprintf(tmp, sizeof tmp, "%s", in);
    int n = 0;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(0, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (n) n--; continue; }
        if (n < 256) part[n++] = t;
    }
    size_t pos = 0;
    if (!n) { snprintf(out, cap, "/"); return; }
    for (int i = 0; i < n && pos + 2 < cap; i++) {
        size_t l = strlen(part[i]);
        if (pos + 1 + l >= cap) break;
        out[pos++] = '/';
        memcpy(out + pos, part[i], l);
        pos += l;
    }
    out[pos] = 0;
}
static int link_escapes(const char *root, const char *link, const char *target) {
    char parent[4096], cand[4096], norm[4096], rp[4096];
    snprintf(parent, sizeof parent, "%s", link);
    char *slash = strrchr(parent, '/');
    if (slash) *slash = 0;
    if (target[0] == '/') snprintf(cand, sizeof cand, "%s", target);
    else snprintf(cand, sizeof cand, "%s/%s", parent, target);
    norm_abs(cand, norm, sizeof norm);
    if (!inside(root, norm)) return 1;
    if (realpath(link, rp) && !inside(root, rp)) return 1;
    return 0;
}
static int scan_links(const char *root, const char *dir, int depth) {
    if (depth > 64) return -1;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int bad = 0;
    struct dirent *e;
    while (!bad && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[4096];
        if (snprintf(child, sizeof child, "%s/%s", dir, e->d_name) >= (int)sizeof child) continue;
        struct stat st;
        if (lstat(child, &st)) continue;
        if (S_ISLNK(st.st_mode)) {
            char allowed[3][4096];
            snprintf(allowed[0], sizeof allowed[0], "%s/escape", root);
            snprintf(allowed[1], sizeof allowed[1], "%s/absescape", root);
            snprintf(allowed[2], sizeof allowed[2], "%s/outdir", root);
            int ok = !strcmp(child, allowed[0]) || !strcmp(child, allowed[1]) || !strcmp(child, allowed[2]);
            if (!ok) {
                char tgt[4096];
                ssize_t n = readlink(child, tgt, sizeof tgt - 1);
                if (n > 0) {
                    tgt[n] = 0;
                    if (link_escapes(root, child, tgt)) bad = 1;
                }
            }
        } else if (S_ISDIR(st.st_mode) && scan_links(root, child, depth + 1)) {
            bad = 1;
        }
    }
    closedir(d);
    return bad;
}

/* ---- request runner ---- */
typedef struct { int fd; const char *root; } Job;
static void *runner(void *arg) {
    Job *j = arg;
    dav_serve(j->fd, j->root);
    return 0;
}
static void run_case(const char *root, const unsigned char *req, size_t len,
                     unsigned char *resp, size_t *rlen) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { perror("socketpair"); exit(1); }
    Job j = {sv[0], root};
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 8 << 20);
    if (pthread_create(&th, &at, runner, &j)) { perror("pthread_create"); exit(1); }
    pthread_attr_destroy(&at);
    size_t off = 0;
    while (off < len) {
        ssize_t w = send(sv[1], req + off, len - off, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (!w) break;
        off += (size_t)w;
    }
    shutdown(sv[1], SHUT_WR);
    size_t total = 0;
    for (;;) {
        struct pollfd pfd = {sv[1], POLLIN, 0};
        int pr = poll(&pfd, 1, 5000);
        if (pr <= 0) break;
        unsigned char tmp[4096];
        ssize_t r = recv(sv[1], tmp, sizeof tmp, 0);
        if (r <= 0) break;
        if (total < MAX_RESP) {
            size_t cp = (size_t)r;
            if (total + cp > MAX_RESP) cp = MAX_RESP - total;
            memcpy(resp + total, tmp, cp);
        }
        total += (size_t)r;
        if (total >= MAX_RESP) break;
    }
    close(sv[1]);
    pthread_join(th, 0);
    *rlen = total < MAX_RESP ? total : MAX_RESP;
}
static void dump_req(const unsigned char *p, size_t n) {
    fprintf(stderr, "request (%zu bytes):\n", n);
    for (size_t i = 0; i < n && i < 4000; i++) {
        unsigned char c = p[i];
        if (c >= 32 && c < 127) fputc(c, stderr);
        else fprintf(stderr, "\\x%02x", c);
    }
    fputc('\n', stderr);
}
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char base[1024], root[1200], outside[1200], p[1400];
    snprintf(base, sizeof base, "%ssfdavfuzz-XXXXXX", tmp);
    if (!mkdtemp(base)) { perror("mkdtemp"); return 1; }
    strcpy(root, base);
    for (int i = 0; i < 8; i++) {
        size_t n = strlen(root);
        snprintf(root + n, sizeof root - n, "/d%d", i);
        if (mkdir(root, 0777)) { perror(root); return 1; }
    }
    char parent[1200];
    strcpy(parent, root);
    snprintf(root, sizeof root, "%s/share", parent);
    if (mkdir(root, 0777)) { perror(root); return 1; }
    snprintf(outside, sizeof outside, "%s/outside", parent);
    if (mkdir(outside, 0777)) { perror(outside); return 1; }
    snprintf(p, sizeof p, "%s/secret", outside);
    write_file(p, "SECRET");
    populate(root, outside);
    char realroot[1200];
    if (!realpath(root, realroot)) { perror("realpath"); return 1; }
    Buf before = {0}, after = {0};
    snapshot(&before, base, root);
    Buf req = {0};
    unsigned char *resp = malloc(MAX_RESP + 1);
    if (!resp) return 1;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double end = ts.tv_sec + ts.tv_nsec / 1e9 + FUZZ_SECONDS;
    unsigned long it = 0;
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (ts.tv_sec + ts.tv_nsec / 1e9 >= end) break;
        if (it % ROUND == 0) populate(root, outside);
        req.n = 0;
        if (req.p) req.p[0] = 0;
        emit_request(&req, it);
        size_t rlen = 0;
        run_case(root, (const unsigned char *)req.p, req.n, resp, &rlen);
        if (rlen >= 9 && memcmp(resp, "HTTP/1.1 ", 9)) {
            fprintf(stderr, "bad response prefix at iter %lu\n", it);
            dump_req((const unsigned char *)req.p, req.n);
            return 1;
        }
        if (scan_links(realroot, realroot, 0)) {
            fprintf(stderr, "ESCAPING SYMLINK after iteration %lu\n", it);
            dump_req((const unsigned char *)req.p, req.n);
            return 1;
        }
        snapshot(&after, base, root);
        if (after.n != before.n || memcmp(after.p, before.p, before.n)) {
            fprintf(stderr, "ESCAPE detected at iteration %lu after %ld cases\n", it, (long)it);
            dump_req((const unsigned char *)req.p, req.n);
            return 1;
        }
        it++;
    }
    printf("WebDAV fuzz passed (%lu requests, %d s, seed %llx)\n", it, FUZZ_SECONDS,
           (unsigned long long)SEED);
    free(resp);
    free(req.p);
    free(before.p);
    free(after.p);
    rm_tree(base);
    return 0;
}
