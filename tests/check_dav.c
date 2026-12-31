// SPDX-License-Identifier: GPL-3.0-only
#include "../src/drop.h"
// make build/check_dav && build/check_dav. Real HTTP requests over a socketpair.
#include "../src/dav.h"
#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { int fd; char buf[16384]; int off, len; } Cli;
typedef struct { int code; char hdr[4096]; char *body; size_t blen; int has_cl; long long cl; } Resp;

static int cfill(Cli *c) {
    if (c->off < c->len) return 1;
    c->off = c->len = 0;
    ssize_t n;
    while ((n = read(c->fd, c->buf, sizeof c->buf)) < 0 && errno == EINTR)
        ;
    if (n <= 0) return 0;
    c->len = (int)n;
    return 1;
}
static int cline(Cli *c, char *out, int max) {
    int n = 0;
    for (;;) {
        if (!cfill(c)) return -1;
        while (c->off < c->len) {
            int ch = c->buf[c->off++];
            if (ch == '\n') {
                if (n && out[n - 1] == '\r') n--;
                out[n] = 0;
                return n;
            }
            assert(n + 1 < max);
            out[n++] = (char)ch;
        }
    }
}
static void crecv(Cli *c, void *p, size_t n) {
    char *b = p;
    while (n) {
        if (!cfill(c)) assert(0);
        int k = c->len - c->off;
        if ((size_t)k > n) k = (int)n;
        memcpy(b, c->buf + c->off, (size_t)k);
        c->off += k, b += k, n -= (size_t)k;
    }
}
static void send_bytes(Cli *c, const void *p, size_t n, int allow_close) {
    const char *b = p;
    while (n) {
        ssize_t w = write(c->fd, b, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            int err = w < 0 ? errno : 0;
            if (allow_close && (err == EPIPE || err == ECONNRESET)) return;
            fprintf(stderr, "csend: %zu bytes left, write returned %zd, errno=%d (%s)\n",
                    n, w, err, strerror(err));
            assert(w > 0);
        }
        b += w, n -= (size_t)w;
    }
}
static void csend(Cli *c, const void *p, size_t n) {
    send_bytes(c, p, n, 0);
}
static int hval(const char *hdr, const char *name, char *out, int cap) {
    size_t nl = strlen(name);
    const char *p = hdr;
    while (*p) {
        const char *e = strchr(p, '\n');
        int l = e ? (int)(e - p) : (int)strlen(p);
        if (l > (int)nl && !strncasecmp(p, name, nl) && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            int vl = (int)(p + l - v);
            if (vl >= cap) vl = cap - 1;
            memcpy(out, v, (size_t)vl);
            out[vl] = 0;
            return 1;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}
static void parse_resp(Cli *c, int head, char *ln, Resp *r) {
    char h[4096] = {0};
    r->code = atoi(ln + 9);
    size_t hn = 0;
    for (;;) {
        int n = cline(c, ln, 4096);
        assert(n >= 0);
        if (!n) break;
        assert(hn + (size_t)n + 2 < sizeof h);
        memcpy(h + hn, ln, (size_t)n), hn += (size_t)n;
        h[hn++] = '\n';
    }
    h[hn] = 0;
    strcpy(r->hdr, h);
    char cl[64];
    int len = 0;
    r->has_cl = hval(r->hdr, "Content-Length", cl, sizeof cl);
    if (r->has_cl) len = atoi(cl);
    r->cl = len;
    r->blen = (size_t)len;
    r->body = 0;
    if (!head && len > 0) {
        r->body = malloc((size_t)len + 1);
        assert(r->body);
        crecv(c, r->body, (size_t)len);
        r->body[len] = 0;
    } else if (len > 0) {
        r->body = malloc((size_t)len + 1);
        assert(r->body);
        r->body[0] = 0;
        if (head) r->blen = (size_t)len;
    }
    if (!r->body) {
        r->body = malloc(1);
        assert(r->body);
        r->body[0] = 0;
    }
}
static void recv_resp(Cli *c, int head, Resp *r) {
    char ln[4096];
    assert(cline(c, ln, sizeof ln) >= 0);
    parse_resp(c, head, ln, r);
}
static int try_resp(Cli *c, int head, Resp *r) { // 0 if the peer closed without a response
    char ln[4096];
    if (cline(c, ln, sizeof ln) < 0) return 0;
    parse_resp(c, head, ln, r);
    return 1;
}
static void csend_try(Cli *c, const void *p, size_t n) { // a refusal can close mid-send
    send_bytes(c, p, n, 1);
}
static void free_resp(Resp *r) { free(r->body); r->body = 0; }
static void send_headers(Cli *c, const char *method, const char *path, const char *extra, size_t blen) {
    char h[4096];
    int n = snprintf(h, sizeof h, "%s %s HTTP/1.1\r\nHost: 10.0.2.2\r\n", method, path);
    int chunked = extra && strcasestr(extra, "Transfer-Encoding");
    if (extra) n += snprintf(h + n, sizeof h - (size_t)n, "%s", extra);
    if (!extra || (!strcasestr(extra, "Content-Length") && !chunked))
        n += snprintf(h + n, sizeof h - (size_t)n, "Content-Length: %zu\r\n", blen);
    n += snprintf(h + n, sizeof h - (size_t)n, "\r\n");
    assert(n > 0 && n < (int)sizeof h);
    csend(c, h, (size_t)n);
}
static void send_req(Cli *c, const char *method, const char *path, const char *extra,
                     const void *body, size_t blen) {
    send_headers(c, method, path, extra, blen);
    if (blen) csend(c, body, blen);
}
static Resp do_req(Cli *c, const char *method, const char *path, const char *extra,
                   const void *body, size_t blen) {
    send_req(c, method, path, extra, body, blen);
    Resp r;
    recv_resp(c, !strcmp(method, "HEAD"), &r);
    return r;
}
static Resp do_req_body(Cli *c, const char *method, const char *path, const char *extra,
                        const char *body) {
    return do_req(c, method, path, extra, body, body ? strlen(body) : 0);
}

static void expect(Cli *c, const char *method, const char *path, const char *extra,
                   const char *body, int code) {
    Resp r = do_req_body(c, method, path, extra, body);
    if (r.code != code) fprintf(stderr, "%s %s: got %d expected %d\n", method, path, r.code, code);
    assert(r.code == code);
    if (code == 204) assert(!r.has_cl);
    else assert(r.has_cl && (size_t)r.cl == r.blen);
    free_resp(&r);
}
// reply_empty closes after rejecting the headers with an unread body.
// Only the body write can race that close. The reply is still mandatory.
static void rejected_put(Cli *c, const char *path, const char *extra, const char *body, int code) {
    send_headers(c, "PUT", path, extra, strlen(body));
    csend_try(c, body, strlen(body));
    Resp r;
    recv_resp(c, 0, &r);
    assert(r.code == code && r.has_cl && r.cl == 0);
    free_resp(&r);
}
static void keep_alive(const Resp *r) {
    char v[64];
    assert(hval(r->hdr, "Connection", v, sizeof v) && !strcasecmp(v, "keep-alive"));
}

static unsigned char big_at(size_t i) { // deterministic per byte: a shifted or repeated block cannot pass
    uint64_t x = (uint64_t)i + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (unsigned char)x;
}
static int read_head(Cli *c, char *hdr, int cap) {
    char ln[4096];
    if (cline(c, ln, sizeof ln) < 0) return -1;
    int code = atoi(ln + 9);
    size_t hn = 0;
    hdr[0] = 0;
    for (;;) {
        int n = cline(c, ln, sizeof ln);
        assert(n >= 0);
        if (!n) break;
        assert(hn + (size_t)n + 2 < (size_t)cap);
        memcpy(hdr + hn, ln, (size_t)n), hn += (size_t)n;
        hdr[hn++] = '\n';
    }
    hdr[hn] = 0;
    return code;
}
static void put_big(Cli *c, const char *path, size_t total) {
    char h[1024];
    int n = snprintf(h, sizeof h, "PUT %s HTTP/1.1\r\nHost: 10.0.2.2\r\nContent-Length: %zu\r\n\r\n", path, total);
    assert(n > 0 && n < (int)sizeof h);
    csend(c, h, (size_t)n);
    unsigned char buf[65536];
    size_t off = 0;
    while (off < total) {
        size_t k = total - off < sizeof buf ? total - off : sizeof buf;
        for (size_t i = 0; i < k; i++) buf[i] = big_at(off + i);
        csend(c, buf, k);
        off += k;
    }
    Resp r;
    recv_resp(c, 0, &r);
    assert(r.code == 201);
    free_resp(&r);
}
static size_t head_len(Cli *c, const char *path) {
    send_req(c, "HEAD", path, 0, 0, 0);
    char hdr[4096];
    assert(read_head(c, hdr, sizeof hdr) == 200);
    char v[64];
    assert(hval(hdr, "Content-Length", v, sizeof v));
    return (size_t)strtoull(v, 0, 10);
}
static void get_big(Cli *c, const char *path, size_t total) {
    char h[1024];
    int n = snprintf(h, sizeof h, "GET %s HTTP/1.1\r\nHost: 10.0.2.2\r\n\r\n", path);
    assert(n > 0 && n < (int)sizeof h);
    csend(c, h, (size_t)n);
    char hdr[4096];
    assert(read_head(c, hdr, sizeof hdr) == 200);
    char v[64];
    assert(hval(hdr, "Content-Length", v, sizeof v) && strtoull(v, 0, 10) == (unsigned long long)total);
    unsigned char buf[65536];
    size_t off = 0;
    while (off < total) {
        size_t k = total - off < sizeof buf ? total - off : sizeof buf;
        crecv(c, buf, k);
        for (size_t i = 0; i < k; i++)
            if (buf[i] != big_at(off + i)) {
                fprintf(stderr, "GET %s: byte %zu got %u want %u\n", path, off + i, buf[i], big_at(off + i));
                assert(0);
            }
        off += k;
    }
}
static void check_big_slice(Cli *c, const char *path, const char *range, size_t start, size_t len, size_t total) {
    Resp r = do_req(c, "GET", path, range, 0, 0);
    if (r.code != 206 || r.blen != len)
        fprintf(stderr, "GET %s %s: got %d len %zu want 206 len %zu\n", path, range, r.code, r.blen, len);
    assert(r.code == 206 && r.blen == len);
    char want[128], got[128];
    snprintf(want, sizeof want, "bytes %zu-%zu/%zu", start, start + len - 1, total);
    assert(hval(r.hdr, "Content-Range", got, sizeof got) && !strcmp(got, want));
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)r.body[i] != big_at(start + i)) {
            fprintf(stderr, "GET %s: slice byte %zu got %u want %u\n", path, start + i,
                    (unsigned char)r.body[i], big_at(start + i));
            assert(0);
        }
    free_resp(&r);
}

static void reconnect(Cli *c, const char *root) {
    close(c->fd);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    dav_start(pair[0], root);
    memset(c, 0, sizeof *c);
    c->fd = pair[1];
}

static void rm_rf(const char *path) {
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", path);
    assert(system(cmd) == 0);
}
static void host_dir(const char *p) { assert(!mkdir(p, 0777)); }
static void host_file(const char *p, const char *data) {
    FILE *f = fopen(p, "w");
    assert(f && fputs(data, f) >= 0 && !fclose(f));
}

#ifdef drop_out_end // the server's calls come here (Makefile): slow, so that an answer sent before the call shows
#undef drop_out_end
void drop_out_end(const char *id);
void slow_out_end(const char *id) { usleep(5000), drop_out_end(id); }
#endif
int main(void) {
    signal(SIGPIPE, SIG_IGN); // the server closes connections on us in the hostile tests
    alarm(30);
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char base[512], root[1024], outside[1024], linkpath[1024];
    snprintf(base, sizeof base, "%ssfdav-XXXXXX", tmp);
    assert(mkdtemp(base));
    snprintf(root, sizeof root, "%s/root", base);
    snprintf(outside, sizeof outside, "%s/outside.txt", base);
    assert(!mkdir(root, 0777));
    FILE *f = fopen(outside, "w");
    assert(f && fputs("SECRET", f) > 0 && !fclose(f));
    snprintf(linkpath, sizeof linkpath, "%s/escape", root);
    assert(!symlink("../outside.txt", linkpath));

    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    dav_start(pair[0], root);
    Cli c = {.fd = pair[1]};
    Resp r;
    const char *items[] = {outside};
    char *batch = drop_stage(items, 1);
    assert(batch && batch[7] == '\n');
    batch[7] = 0;
    char url[128];
    snprintf(url, sizeof url, "/_drop/%s/outside.txt", batch);
    for (int i = 0; i < 2; i++) {
        if (i) reconnect(&c, NULL);
        if (!i) {
            expect(&c, "MKCOL", "/_out/abc12345", 0, 0, 201);
            expect(&c, "MKCOL", "/_out/abc12345/Sub", 0, 0, 201);
            expect(&c, "PUT", "/_out/abc12345/Sub/a%20%23.txt", "If-None-Match: *\r\n", "hello", 201);
            expect(&c, "PUT", "/_out/abc12345/Sub/a%20%23.txt", "If-None-Match: *\r\n", "", 412);
            expect(&c, "PUT", "/_out/abc12345/Sub/empty", 0, "", 201);
            expect(&c, "MKCOL", "/_out/abc12345/Sub/emptydir", 0, 0, 201);
        } else { // a claimed batch takes no more writes, not even a MKCOL that would make it again
            expect(&c, "MKCOL", "/_out/abc12345", 0, 0, 403);
            expect(&c, "PUT", "/_out/abc12345/x", 0, "", 403);
        }
        expect(&c, "GET", "/_out/abc12345/Sub/a%20%23.txt", 0, 0, 403);
        expect(&c, "PUT", "/_out/abc12345/%2e%2e/x", 0, "", 403);
        expect(&c, "MKCOL", "/_out/notanid", 0, 0, 403);
        expect(&c, "DELETE", "/_out", 0, 0, 403);
        assert(!drop_claim("../_drop") && !drop_claim("_drop"));
        for (int k = 0; !i && k < 20; k++) { // complete as soon as the last answer is in
            char id[9], url[32];
            snprintf(id, sizeof id, "%08x", 0xc1a10000 + k), snprintf(url, sizeof url, "/_out/%s", id);
            expect(&c, "MKCOL", url, 0, 0, 201);
            snprintf(url, sizeof url, "/_out/%s/f", id);
            expect(&c, "PUT", url, 0, "x", 201);
            assert(drop_claim(id));
            drop_discard(id);
        }
        if (!i) {
            assert(drop_claim("abc12345") && !drop_claim("abc12345"));
        } else assert(!drop_claim("abc12345"));
        char claimed[1024], contents[6] = {0};
        snprintf(claimed, sizeof claimed, "%s/abc12345/Sub/a #.txt", drop_root());
        FILE *uploaded = fopen(claimed, "rb");
        assert(uploaded && fread(contents, 1, 5, uploaded) == 5 && !strcmp(contents, "hello"));
        fclose(uploaded);
        r = do_req(&c, "GET", url, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "SECRET"));
        free_resp(&r);
        r = do_req(&c, "PROPFIND", url, "Depth: 0\r\n", 0, 0);
        assert(r.code == 207 && strstr(r.body, url));
        free_resp(&r);
        r = do_req(&c, "DELETE", url, 0, 0, 0);
        assert(r.code == 403);
        free_resp(&r);
    }
    drop_done(batch);
    free(batch);
    r = do_req(&c, "GET", url, 0, 0, 0);
    assert(r.code == 404);
    free_resp(&r);
    char *image = drop_image("P\0NG", 4, "BM\0P", 4);
    assert(image && !strcmp(image + 7, "\nimage.png"));
    for (int i = 0; i < 2; i++) {
        snprintf(url, sizeof url, "/_drop/%.7s/image.%s", image, i ? "bmp" : "png");
        r = do_req(&c, "GET", url, 0, 0, 0);
        assert(r.code == 200 && r.blen == 4 && !memcmp(r.body, i ? "BM\0P" : "P\0NG", 4));
        free_resp(&r);
        rejected_put(&c, url, 0, "replace", 403);
        reconnect(&c, NULL);
    }
    image[7] = 0;
    drop_done(image);
    free(image);
    expect(&c, "GET", url, 0, 0, 404);
    reconnect(&c, root);

    r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
    assert(r.code == 200);
    char v[512];
    assert(hval(r.hdr, "Allow", v, sizeof v) && strstr(v, "PROPFIND") && strstr(v, "LOCK"));
    assert(hval(r.hdr, "DAV", v, sizeof v) && !strcmp(v, "1, 2"));
    assert(hval(r.hdr, "MS-Author-Via", v, sizeof v) && !strcmp(v, "DAV"));
    free_resp(&r);

    const char *pf = "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:prop>"
                     "<D:displayname/><D:resourcetype/><D:getetag/><D:Win32FileAttributes/>"
                     "<D:nosuchprop/></D:prop></D:propfind>";
    r = do_req_body(&c, "PROPFIND", "/", "Depth: 0\r\n", pf);
    assert(r.code == 207);
    assert(strstr(r.body, "<D:multistatus"));
    assert(strstr(r.body, "<D:collection/>"));
    assert(strstr(r.body, "Win32FileAttributes"));
    assert(strstr(r.body, "404 Not Found") && strstr(r.body, "nosuchprop"));
    free_resp(&r);

    expect(&c, "MKCOL", "/dir", 0, 0, 201);
    expect(&c, "MKCOL", "/dir", 0, 0, 405);
    expect(&c, "MKCOL", "/missing/child", 0, 0, 409);
    rejected_put(&c, "/no/such/file", 0, "x", 409);
    reconnect(&c, root);
    expect(&c, "PUT", "/dir/hello.txt", 0, "hello world", 201);
    r = do_req_body(&c, "PUT", "/dir/hello.txt", 0, "hello brave world");
    assert(r.code == 204);
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/hello.txt", 0, 0, 0);
    assert(r.code == 200 && r.blen == 17 && !strcmp(r.body, "hello brave world"));
    assert(r.has_cl && r.cl == 17 && r.blen == 17);
    keep_alive(&r);
    free_resp(&r);
    // Windows' WebClient uses no connection twice, and refuses the drive once about ten are open: its own end at once.
    r = do_req(&c, "GET", "/dir/hello.txt", "User-Agent: Microsoft-WebDAV-MiniRedir/10.0.19045\r\n", 0, 0);
    char conn[64];
    assert(r.code == 200 && r.blen == 17 && hval(r.hdr, "Connection", conn, sizeof conn) && !strcasecmp(conn, "close"));
    free_resp(&r);
    reconnect(&c, root);
    r = do_req(&c, "HEAD", "/dir/hello.txt", 0, 0, 0);
    assert(r.code == 200 && hval(r.hdr, "Content-Length", v, sizeof v) && atoi(v) == 17);
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/hello.txt", "Range: bytes=0-4\r\n", 0, 0);
    assert(r.code == 206 && r.blen == 5 && !memcmp(r.body, "hello", 5));
    assert(hval(r.hdr, "Content-Range", v, sizeof v) && !strcmp(v, "bytes 0-4/17"));
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/hello.txt", "Range: bytes=6-\r\n", 0, 0);
    assert(r.code == 206 && !strcmp(r.body, "brave world"));
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/hello.txt", "Range: bytes=-5\r\n", 0, 0);
    assert(r.code == 206 && !strcmp(r.body, "world"));
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/hello.txt", "Range: bytes=99-\r\n", 0, 0);
    assert(r.code == 416);
    free_resp(&r);

    expect(&c, "PUT", "/dir/caf%C3%A9%20x.txt", 0, "cafe", 201);
    r = do_req(&c, "GET", "/dir/caf%C3%A9%20x.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "cafe"));
    free_resp(&r);
    r = do_req_body(&c, "PROPFIND", "/dir", "Depth: 1\r\n",
                    "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:allprop/></D:propfind>");
    assert(r.code == 207 && r.has_cl && (size_t)r.cl == r.blen);
    keep_alive(&r);
    assert(strstr(r.body, "/dir/hello.txt"));
    assert(strstr(r.body, "/dir/caf%C3%A9%20x.txt"));
    assert(strstr(r.body, "caf\xc3\xa9 x.txt"));
    assert(strstr(r.body, "xmlns:M=\"urn:schemas-microsoft-com:\""));
    assert(strstr(r.body, "<M:Win32CreationTime>") && strstr(r.body, "<M:Win32LastAccessTime>"));
    assert(strstr(r.body, "<M:Win32LastModifiedTime>") && strstr(r.body, "<M:Win32FileAttributes>"));
    assert(!strstr(r.body, "<D:Win32"));
    assert(strstr(r.body, "<D:getcontentlength>17</D:getcontentlength>"));
    assert(strstr(r.body, "<D:getlastmodified>") && strstr(r.body, "<D:creationdate>"));
    assert(strstr(r.body, "<D:resourcetype><D:collection/></D:resourcetype>"));
    free_resp(&r);
    const char *pfprops = "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\" "
                          "xmlns:M=\"urn:schemas-microsoft-com:\"><D:prop>"
                          "<D:getcontentlength/><D:getlastmodified/><D:creationdate/>"
                          "<D:resourcetype/><M:Win32FileAttributes/><M:Win32LastModifiedTime/>"
                          "</D:prop></D:propfind>";
    // Windows XP's guest tools' name for the root: the same folder, and the answer keeps the name
    r = do_req_body(&c, "PROPFIND", "/_MAC/dir", "Depth: 1\r\n", pfprops);
    assert(r.code == 207 && strstr((char *)r.body, "<D:href>/_mac/dir/</D:href>") && !strstr((char *)r.body, "<D:href>/dir"));
    free_resp(&r);
    r = do_req_body(&c, "PROPFIND", "/_mac", "Depth: 0\r\n", pfprops);
    assert(r.code == 207 && strstr((char *)r.body, "<D:href>/_mac/</D:href>"));
    free_resp(&r);
    expect(&c, "PUT", "/_mac/xp.txt", "", "xp", 201);
    expect(&c, "MOVE", "/_mac/xp.txt", "Destination: http://10.0.2.2/_mac/xp2.txt\r\n", 0, 201);
    expect(&c, "DELETE", "/xp2.txt", "", 0, 204);
    r = do_req_body(&c, "PROPFIND", "/dir", "Depth: 1\r\n", pfprops);
    assert(r.code == 207 && r.has_cl && (size_t)r.cl == r.blen);
    keep_alive(&r);
    assert(strstr(r.body, "<D:getcontentlength>17</D:getcontentlength>"));
    assert(strstr(r.body, "<D:getlastmodified>") && strstr(r.body, "<D:creationdate>"));
    assert(strstr(r.body, "<D:resourcetype><D:collection/></D:resourcetype>"));
    assert(strstr(r.body, "<M:Win32FileAttributes>00000020</M:Win32FileAttributes>"));
    assert(strstr(r.body, "<M:Win32FileAttributes>00000010</M:Win32FileAttributes>"));
    assert(strstr(r.body, "<M:Win32LastModifiedTime>"));
    free_resp(&r);

    { // PUT replies carry ETag/Last-Modified; conditionals revalidate without a body
        r = do_req_body(&c, "PUT", "/cond.txt", 0, "etag test one");
        assert(r.code == 201 && r.has_cl && r.cl == 0);
        keep_alive(&r);
        char etag[128], lm[128], ge[128], gl[128], hdr[512];
        assert(hval(r.hdr, "ETag", etag, sizeof etag) && etag[0] == '"');
        assert(hval(r.hdr, "Last-Modified", lm, sizeof lm));
        free_resp(&r);
        r = do_req(&c, "GET", "/cond.txt", 0, 0, 0);
        assert(r.code == 200 && r.blen == 13 && !strcmp(r.body, "etag test one"));
        assert(r.has_cl && r.cl == 13);
        assert(hval(r.hdr, "ETag", ge, sizeof ge) && !strcmp(ge, etag));
        assert(hval(r.hdr, "Last-Modified", gl, sizeof gl) && !strcmp(gl, lm));
        free_resp(&r);
        snprintf(hdr, sizeof hdr, "If-None-Match: %s\r\n", etag);
        r = do_req(&c, "GET", "/cond.txt", hdr, 0, 0);
        assert(r.code == 304 && r.blen == 0 && !r.has_cl);
        assert(hval(r.hdr, "ETag", ge, sizeof ge) && !strcmp(ge, etag));
        keep_alive(&r);
        free_resp(&r);
        snprintf(hdr, sizeof hdr, "If-Modified-Since: %s\r\n", lm);
        r = do_req(&c, "GET", "/cond.txt", hdr, 0, 0);
        assert(r.code == 304 && r.blen == 0);
        free_resp(&r);
        r = do_req(&c, "GET", "/cond.txt", "If-None-Match: \"nope\"\r\n", 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "etag test one"));
        free_resp(&r);
        snprintf(hdr, sizeof hdr, "If-Match: W/%s\r\n", etag);
        r = do_req(&c, "GET", "/cond.txt", hdr, 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        snprintf(hdr, sizeof hdr, "If-Match: \"wrong\"\r\n");
        rejected_put(&c, "/cond.txt", hdr, "nope", 412);
        reconnect(&c, root);
        snprintf(hdr, sizeof hdr, "If-Match: %s\r\n", etag);
        r = do_req_body(&c, "PUT", "/cond.txt", hdr, "etag test two");
        assert(r.code == 204 && r.has_cl == 0);
        keep_alive(&r);
        assert(hval(r.hdr, "ETag", etag, sizeof etag));
        free_resp(&r);
        r = do_req(&c, "GET", "/cond.txt", 0, 0, 0);
        assert(r.code == 200 && r.blen == 13 && !strcmp(r.body, "etag test two"));
        assert(hval(r.hdr, "ETag", ge, sizeof ge) && !strcmp(ge, etag));
        free_resp(&r);
    }

    const char *chunks = "3\r\nabc\r\n4\r\ndefg\r\n0\r\n\r\n";
    send_req(&c, "PUT", "/chunk.txt", "Transfer-Encoding: chunked\r\n", chunks, strlen(chunks));
    recv_resp(&c, 0, &r);
    assert(r.code == 201);
    free_resp(&r);
    r = do_req(&c, "GET", "/chunk.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "abcdefg"));
    free_resp(&r);

    r = do_req_body(&c, "PROPPATCH", "/dir/hello.txt", 0,
                    "<?xml version=\"1.0\"?><D:propertyupdate xmlns:D=\"DAV:\"><D:set><D:prop>"
                    "<D:customprop>V</D:customprop></D:prop></D:set></D:propertyupdate>");
    assert(r.code == 207 && strstr(r.body, "customprop") && strstr(r.body, "200 OK"));
    free_resp(&r);

    r = do_req_body(&c, "LOCK", "/dir/hello.txt", "Depth: 0\r\n",
                    "<?xml version=\"1.0\"?><D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/>"
                    "</D:lockscope><D:locktype><D:write/></D:locktype><D:owner>me</D:owner></D:lockinfo>");
    assert(r.code == 200);
    assert(hval(r.hdr, "Lock-Token", v, sizeof v) && !strncmp(v, "<opaquelocktoken:", 17));
    assert(strstr(r.body, "opaquelocktoken:") && strstr(r.body, "lockdiscovery"));
    free_resp(&r);
    r = do_req(&c, "UNLOCK", "/dir/hello.txt", "Lock-Token: <opaquelocktoken:test>\r\n", 0, 0);
    assert(r.code == 204);
    free_resp(&r);
    r = do_req_body(&c, "LOCK", "/newlock.txt", 0, "<D:lockinfo xmlns:D=\"DAV:\"/>");
    assert(r.code == 201);
    free_resp(&r);
    r = do_req(&c, "GET", "/newlock.txt", 0, 0, 0);
    assert(r.code == 200 && r.blen == 0);
    free_resp(&r);

    { // WebClient's write sequence: LOCK, refresh, PUT, GET and UNLOCK stay on one socket
        char tok[128];
        r = do_req_body(&c, "LOCK", "/ka.txt", "Depth: 0\r\n",
                        "<?xml version=\"1.0\"?><D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/>"
                        "</D:lockscope><D:locktype><D:write/></D:locktype></D:lockinfo>");
        assert(r.code == 200 || r.code == 201);
        assert(r.has_cl && (size_t)r.cl == r.blen && r.blen > 0);
        keep_alive(&r);
        assert(hval(r.hdr, "Lock-Token", v, sizeof v) && !strncmp(v, "<opaquelocktoken:", 17));
        snprintf(tok, sizeof tok, "%s", v);
        free_resp(&r);
        char extra[256];
        snprintf(extra, sizeof extra, "If: (%s)\r\n", tok);
        r = do_req_body(&c, "LOCK", "/ka.txt", extra, 0);
        assert(r.code == 200);
        keep_alive(&r);
        assert(hval(r.hdr, "Lock-Token", v, sizeof v) && strstr(tok, v));
        free_resp(&r);
        snprintf(extra, sizeof extra, "If: (%s)\r\n", tok);
        r = do_req_body(&c, "PUT", "/ka.txt", extra, "locked keepalive body");
        assert((r.code == 201 && r.has_cl && r.cl == 0) || (r.code == 204 && !r.has_cl));
        keep_alive(&r);
        assert(hval(r.hdr, "ETag", v, sizeof v));
        free_resp(&r);
        r = do_req(&c, "GET", "/ka.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "locked keepalive body"));
        assert(r.has_cl && r.cl == (long long)r.blen);
        keep_alive(&r);
        free_resp(&r);
        snprintf(extra, sizeof extra, "Lock-Token: %s\r\n", tok);
        r = do_req(&c, "UNLOCK", "/ka.txt", extra, 0, 0);
        assert(r.code == 204 && r.blen == 0);
        keep_alive(&r);
        free_resp(&r);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200 && r.has_cl && r.cl == 0);
        keep_alive(&r);
        free_resp(&r);
    }

    r = do_req(&c, "COPY", "/dir/hello.txt",
               "Destination: http://10.0.2.2/dir/copied.txt\r\nOverwrite: T\r\n", 0, 0);
    assert(r.code == 201);
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/copied.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "hello brave world"));
    free_resp(&r);
    r = do_req(&c, "COPY", "/dir/hello.txt",
               "Destination: /dir/copied.txt\r\nOverwrite: F\r\n", 0, 0);
    assert(r.code == 412);
    free_resp(&r);
    r = do_req(&c, "COPY", "/dir/hello.txt",
               "Destination: /dir/copied.txt\r\nOverwrite: T\r\n", 0, 0);
    assert(r.code == 204);
    free_resp(&r);
    r = do_req(&c, "MOVE", "/dir/copied.txt",
               "Destination: http://10.0.2.2/dir/moved.txt\r\nOverwrite: F\r\n", 0, 0);
    assert(r.code == 201);
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/copied.txt", 0, 0, 0);
    assert(r.code == 404);
    free_resp(&r);
    r = do_req(&c, "GET", "/dir/moved.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "hello brave world"));
    free_resp(&r);
    r = do_req(&c, "MOVE", "/dir/moved.txt", "Destination: /nope/x.txt\r\n", 0, 0);
    assert(r.code == 409);
    free_resp(&r);
    expect(&c, "DELETE", "/dir/moved.txt", 0, 0, 204);
    expect(&c, "DELETE", "/dir/moved.txt", 0, 0, 404);

    expect(&c, "MKCOL", "/tree", 0, 0, 201);
    expect(&c, "MKCOL", "/tree/sub", 0, 0, 201);
    expect(&c, "PUT", "/tree/a.txt", 0, "a", 201);
    expect(&c, "PUT", "/tree/sub/b.txt", 0, "b", 201);
    expect(&c, "COPY", "/tree", "Destination: /treecopy\r\n", 0, 201);
    r = do_req(&c, "GET", "/treecopy/sub/b.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "b"));
    free_resp(&r);
    expect(&c, "DELETE", "/tree", 0, 0, 204);
    expect(&c, "GET", "/tree", 0, 0, 404);
    expect(&c, "DELETE", "/treecopy", 0, 0, 204);

    expect(&c, "GET", "/../outside.txt", 0, 0, 403);
    expect(&c, "GET", "/%2e%2e/outside.txt", 0, 0, 403);
    expect(&c, "GET", "/dir/../../outside.txt", 0, 0, 403);
    expect(&c, "GET", "/escape", 0, 0, 403);
    expect(&c, "GET", "/dir/%00", 0, 0, 403);
    rejected_put(&c, "/escape", 0, "overwrite", 403);
    reconnect(&c, root);

    size_t big = 4 * 1024 * 1024 + 123;
    unsigned char *data = malloc(big);
    assert(data);
    for (size_t i = 0; i < big; i++) data[i] = (unsigned char)(i * 131 + 7);
    send_req(&c, "PUT", "/big.bin", 0, data, big);
    recv_resp(&c, 0, &r);
    assert(r.code == 201 && r.has_cl && r.cl == 0);
    keep_alive(&r);
    assert(hval(r.hdr, "ETag", v, sizeof v) && hval(r.hdr, "Last-Modified", v, sizeof v));
    free_resp(&r);
    r = do_req(&c, "GET", "/big.bin", 0, 0, 0);
    assert(r.code == 200 && r.has_cl && r.blen == big && r.cl == (long long)big &&
           !memcmp(r.body, data, big));
    keep_alive(&r);
    free_resp(&r);
    r = do_req(&c, "GET", "/big.bin", "Range: bytes=1048570-1048580\r\n", 0, 0);
    assert(r.code == 206 && r.blen == 11 && !memcmp(r.body, data + 1048570, 11));
    free_resp(&r);
    r = do_req(&c, "GET", "/big.bin", "Range: bytes=-17\r\n", 0, 0);
    assert(r.code == 206 && r.blen == 17 && !memcmp(r.body, data + big - 17, 17));
    free_resp(&r);
    free(data);

    expect(&c, "FROB", "/", 0, 0, 501);

    assert(!symlink("dir/hello.txt", (snprintf(linkpath, sizeof linkpath, "%s/inside", root), linkpath)));
    r = do_req(&c, "GET", "/inside", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "hello brave world"));
    free_resp(&r);

    r = do_req(&c, "GET", "/", 0, 0, 0); // the directory page hides links out of the share
    assert(r.code == 200 && !strstr(r.body, "escape"));
    free_resp(&r);

    expect(&c, "PUT", "/notes.txt", 0, "case", 201); // a case-only rename must not delete the file
    r = do_req(&c, "MOVE", "/notes.txt", "Destination: /Notes.txt\r\nOverwrite: T\r\n", 0, 0);
    assert(r.code == 201 || r.code == 204);
    free_resp(&r);
    r = do_req(&c, "GET", "/Notes.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "case"));
    free_resp(&r);
    expect(&c, "MKCOL", "/Project", 0, 0, 201);
    expect(&c, "PUT", "/Project/f.txt", 0, "pf", 201);
    r = do_req(&c, "MOVE", "/Project", "Destination: /project\r\nOverwrite: T\r\n", 0, 0);
    assert(r.code == 201 || r.code == 204);
    free_resp(&r);
    r = do_req(&c, "GET", "/project/f.txt", 0, 0, 0);
    assert(r.code == 200 && !strcmp(r.body, "pf"));
    free_resp(&r);

    { // a MOVE or COPY that fails must leave what it was replacing as it was
        char ro[1024], f[1024];
        expect(&c, "MKCOL", "/keep", 0, 0, 201);
        expect(&c, "PUT", "/keep/file.txt", 0, "old", 201);
        expect(&c, "MKCOL", "/keep/dir", 0, 0, 201);
        expect(&c, "PUT", "/keep/dir/in.txt", 0, "old in", 201);
        expect(&c, "MKCOL", "/ro", 0, 0, 201);
        expect(&c, "PUT", "/ro/new.txt", 0, "new", 201);
        expect(&c, "MKCOL", "/ro/newdir", 0, 0, 201);
        expect(&c, "PUT", "/ro/newdir/n.txt", 0, "new n", 201);
        snprintf(ro, sizeof ro, "%s/ro", root);
        snprintf(f, sizeof f, "%s/ro/newdir/n.txt", root);
        assert(!chmod(f, 0) && !chmod(ro, 0555)); // nothing can be moved out, and n.txt cannot be read
        static const char *const bad[][3] = {
            {"MOVE", "/ro/new.txt", "/keep/file.txt"}, {"MOVE", "/ro/new.txt", "/keep/dir"},
            {"MOVE", "/ro/newdir", "/keep/file.txt"},  {"MOVE", "/ro/newdir", "/keep/dir"},
            {"COPY", "/ro/newdir", "/keep/file.txt"},  {"COPY", "/ro/newdir", "/keep/dir"},
        };
        for (int i = 0; i < 6; i++) {
            char h[256];
            snprintf(h, sizeof h, "Destination: %s\r\nOverwrite: T\r\n", bad[i][2]);
            r = do_req(&c, bad[i][0], bad[i][1], h, 0, 0);
            assert(r.code >= 400);
            free_resp(&r);
            r = do_req(&c, "GET", "/keep/file.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "old"));
            free_resp(&r);
            r = do_req(&c, "GET", "/keep/dir/in.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "old in"));
            free_resp(&r);
        }
        assert(!chmod(ro, 0755) && !chmod(f, 0644));
        // the same replacements, now possible: file over directory, directory over file, directory over directory
        expect(&c, "COPY", "/ro/new.txt", "Destination: /keep/dir\r\nOverwrite: T\r\n", 0, 204);
        expect(&c, "COPY", "/ro/newdir", "Destination: /keep/file.txt\r\nOverwrite: T\r\n", 0, 204);
        r = do_req(&c, "GET", "/keep/dir", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "new"));
        free_resp(&r);
        expect(&c, "MOVE", "/ro/newdir", "Destination: /keep/file.txt\r\nOverwrite: T\r\n", 0, 204);
        expect(&c, "MOVE", "/ro/new.txt", "Destination: /keep/dir\r\nOverwrite: T\r\n", 0, 204);
        r = do_req(&c, "GET", "/keep/file.txt/n.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "new n"));
        free_resp(&r);
        snprintf(f, sizeof f, "%s/keep", root);
        DIR *kd = opendir(f);
        assert(kd);
        int left = 0;
        for (struct dirent *de; (de = readdir(kd));) left++;
        closedir(kd);
        assert(left == 4); // ".", "..", dir, file.txt: nothing set aside stays behind
    }

    { // replacing a directory with something from inside it, named in another case, must not delete it
        expect(&c, "MKCOL", "/Case", 0, 0, 201);
        expect(&c, "PUT", "/Case/a.txt", 0, "ca", 201);
        expect(&c, "PUT", "/Case/b.txt", 0, "cb", 201);
        expect(&c, "MKCOL", "/Case/sub", 0, 0, 201);
        static const char *const in[][3] = {
            {"MOVE", "/Case/a.txt", "/case"}, {"COPY", "/Case/a.txt", "/case"}, {"MOVE", "/Case/a.txt", "/Case"},
            {"MOVE", "/Case/sub", "/case"},   {"COPY", "/Case/sub", "/case"},   {"COPY", "/case", "/Case/sub/x"},
            {"MOVE", "/case", "/Case/sub/x"},
        };
        for (int i = 0; i < 7; i++) {
            char h[256];
            snprintf(h, sizeof h, "Destination: %s\r\nOverwrite: T\r\n", in[i][2]);
            expect(&c, in[i][0], in[i][1], h, 0, 403);
            r = do_req(&c, "GET", "/Case/a.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "ca"));
            free_resp(&r);
            r = do_req(&c, "GET", "/Case/b.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "cb"));
            free_resp(&r);
        }
    }

    { // a directory holding something that cannot be deleted is not replaced, and stays whole
        char sub[1024], lk[1024];
        expect(&c, "MKCOL", "/hold", 0, 0, 201);
        expect(&c, "MKCOL", "/hold/dir", 0, 0, 201);
        expect(&c, "PUT", "/hold/dir/a.txt", 0, "ha", 201);
        expect(&c, "MKCOL", "/hold/dir/sub", 0, 0, 201);
        expect(&c, "PUT", "/hold/dir/sub/x.txt", 0, "hx", 201);
        expect(&c, "PUT", "/hold/new.txt", 0, "hn", 201);
        snprintf(sub, sizeof sub, "%s/hold/dir/sub", root);
        snprintf(lk, sizeof lk, "%s/hold/dir/sub/x.txt", root);
        for (int i = 0; i < 4; i++) {
            if (i < 2) assert(!chmod(sub, 0555));
            else assert(!chflags(lk, UF_IMMUTABLE));
            expect(&c, i & 1 ? "COPY" : "MOVE", "/hold/new.txt", "Destination: /hold/dir\r\nOverwrite: T\r\n", 0, 403);
            assert(!chmod(sub, 0755) && !chflags(lk, 0));
            r = do_req(&c, "GET", "/hold/dir/a.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "ha"));
            free_resp(&r);
            r = do_req(&c, "GET", "/hold/dir/sub/x.txt", 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "hx"));
            free_resp(&r);
        }
        expect(&c, "MOVE", "/hold/new.txt", "Destination: /hold/dir\r\nOverwrite: T\r\n", 0, 204);
    }

    { // a relative symlink moved up must not come to point outside the share
        char p1[1024], p2[1024], p3[1024];
        snprintf(p1, sizeof p1, "%s/a", root);
        assert(!mkdir(p1, 0777));
        snprintf(p2, sizeof p2, "%s/a/b", root);
        assert(!mkdir(p2, 0777));
        snprintf(p3, sizeof p3, "%s/inside-host.txt", root);
        FILE *hf = fopen(p3, "w");
        assert(hf && fputs("in", hf) > 0 && !fclose(hf));
        snprintf(p1, sizeof p1, "%s/a/b/link", root);
        assert(!symlink("../../inside-host.txt", p1));
        r = do_req(&c, "GET", "/a/b/link", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "in"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/a/b/link", "Destination: /link\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "GET", "/a/b/link", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "in"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/a/b/link", "Destination: /a/b/link2\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/a/b/link2", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "in"));
        free_resp(&r);
    }

    { // moving a directory must not carry a relative symlink out of the share
        char d1[1024];
        snprintf(d1, sizeof d1, "%s/mvdir", root);
        assert(!mkdir(d1, 0777));
        snprintf(d1, sizeof d1, "%s/mvdir/a", root);
        assert(!mkdir(d1, 0777));
        snprintf(d1, sizeof d1, "%s/mvdir/a/b", root);
        assert(!mkdir(d1, 0777));
        snprintf(d1, sizeof d1, "%s/mvdir/inside-host.txt", root);
        FILE *hf = fopen(d1, "w");
        assert(hf && fputs("stay", hf) > 0 && !fclose(hf));
        snprintf(d1, sizeof d1, "%s/mvdir/a/b/link", root);
        assert(!symlink("../../inside-host.txt", d1));
        r = do_req(&c, "GET", "/mvdir/a/b/link", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "stay"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/mvdir/a/b", "Destination: /mvdir-out\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "GET", "/mvdir/a/b/link", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "stay"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/mvdir/a/b", "Destination: /mvdir/a/b2\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/mvdir/a/b2/link", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "stay"));
        free_resp(&r);
    }

    { // a symlink with an absolute target outside the share: MOVE must refuse it
        char lp[1024], tgt[1024];
        snprintf(lp, sizeof lp, "%s/absescape", root);
        snprintf(tgt, sizeof tgt, "%s/../../etc/x", root);
        assert(!symlink(tgt, lp));
        r = do_req(&c, "MOVE", "/absescape", "Destination: /absescape2\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403 || r.code == 404); // refused; dangling target currently gives 404
        free_resp(&r);
        struct stat lst;
        char lp2[1024];
        snprintf(lp2, sizeof lp2, "%s/absescape2", root);
        assert(!lstat(lp, &lst) && S_ISLNK(lst.st_mode));
        assert(lstat(lp2, &lst) != 0 && errno == ENOENT);
        r = do_req(&c, "GET", "/absescape", 0, 0, 0);
        assert(r.code == 403 || r.code == 404);
        free_resp(&r);
        r = do_req(&c, "GET", "/absescape2", 0, 0, 0);
        assert(r.code == 404);
        free_resp(&r);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }

    { // deep trees: COPY past the depth cap and DELETE past its cap fail, never crash
        char deep[1024];
        snprintf(deep, sizeof deep, "%s/deep", root);
        assert(!mkdir(deep, 0777));
        for (int i = 0; i < 80; i++) {
            assert(strlen(deep) + 2 < sizeof deep);
            strcat(deep, "/a");
            assert(!mkdir(deep, 0777));
        }
        strcat(deep, "/leaf.txt");
        FILE *hf = fopen(deep, "w");
        assert(hf && fputs("deepdata", hf) > 0 && !fclose(hf));
        r = do_req(&c, "COPY", "/deep", "Destination: /deepcopy\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "GET", "/deepcopy", 0, 0, 0);
        assert(r.code == 404);
        free_resp(&r);
        char deep2[1024];
        snprintf(deep2, sizeof deep2, "%s/del300", root);
        assert(!mkdir(deep2, 0777));
        for (int i = 0; i < 300; i++) {
            assert(strlen(deep2) + 2 < sizeof deep2);
            strcat(deep2, "/d");
            assert(!mkdir(deep2, 0777));
        }
        r = do_req(&c, "DELETE", "/del300", 0, 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        char deep3[1024];
        snprintf(deep3, sizeof deep3, "%s/del70", root);
        assert(!mkdir(deep3, 0777));
        for (int i = 0; i < 70; i++) {
            assert(strlen(deep3) + 2 < sizeof deep3);
            strcat(deep3, "/d");
            assert(!mkdir(deep3, 0777));
        }
        r = do_req(&c, "DELETE", "/del70", 0, 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0); // still alive after both
        assert(r.code == 200);
        free_resp(&r);
    }

    { // hostile XML bodies: unterminated comment / PI at the exact allocation boundary, deep nesting
        char *body = malloc(1025);
        assert(body);
        memset(body, 'x', 1024);
        memcpy(body, "<D:propfind xmlns:D=\"DAV:\">", 28);
        memcpy(body + 1020, "<!--", 4);
        body[1024] = 0;
        r = do_req(&c, "PROPFIND", "/", "Depth: 0\r\n", body, 1024);
        assert(r.code == 207);
        free_resp(&r);
        memset(body, 'x', 1024);
        memcpy(body, "<?xml version=\"1.0\"?>", 21);
        memcpy(body + 1022, "<?", 2);
        body[1024] = 0;
        r = do_req(&c, "PROPFIND", "/", "Depth: 0\r\n", body, 1024);
        assert(r.code == 207);
        free_resp(&r);
        free(body);
        char *nest = malloc(16000);
        assert(nest);
        strcpy(nest, "<D:propfind xmlns:D=\"DAV:\"><D:prop>");
        for (int i = 0; i < 5000; i++) strcat(nest, "<a>");
        strcat(nest, "<D:displayname/></D:prop></D:propfind>");
        r = do_req(&c, "PROPFIND", "/", "Depth: 0\r\n", nest, strlen(nest));
        assert(r.code == 207);
        free_resp(&r);
        free(nest);
    }

    { // a directory with very many files: Depth 1 streams every entry with an exact length
        char many[1024];
        snprintf(many, sizeof many, "%s/many", root);
        assert(!mkdir(many, 0777));
        for (int i = 0; i < 20000; i++) {
            char one[1200];
            snprintf(one, sizeof one, "%s/f%05d", many, i);
            FILE *hf = fopen(one, "w");
            assert(hf && !fclose(hf));
        }
        r = do_req(&c, "PROPFIND", "/many", "Depth: 1\r\n", 0, 0);
        assert(r.code == 207 && r.has_cl && (size_t)r.cl == r.blen && r.blen > 8 << 20);
        keep_alive(&r);
        assert(strstr(r.body, "/many/f00000") && strstr(r.body, "/many/f19999"));
        int responses = 0;
        for (const char *q = r.body; (q = strstr(q, "<D:response>")); q++) responses++;
        assert(responses == 20001);
        free_resp(&r);
    }

    { // smuggling and framing: duplicate CL, TE+CL, bogus TE, non-digit CL
        const char *raws[] = {
            "PUT /s1.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx",
            "PUT /s1b.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nx",
            "PUT /s2.txt HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n0\r\n\r\n",
            "PUT /s3.txt HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: notchunked\r\nContent-Length: 1\r\n\r\nx",
            "PUT /s4.txt HTTP/1.1\r\nHost: x\r\nContent-Length: +5\r\n\r\nhello",
            "PUT /s5.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 5x\r\n\r\nhello",
            "PUT /s6.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 18446744073709551616\r\n\r\n",
            "PUT /s7.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 18446744073709551621\r\n\r\n",
        };
        for (size_t i = 0; i < sizeof raws / sizeof raws[0]; i++) {
            csend(&c, raws[i], strlen(raws[i]));
            recv_resp(&c, 0, &r);
            assert(r.code == 400);
            free_resp(&r);
            reconnect(&c, root);
        }
        char *pad = malloc(9200); // a header line past the size limit
        assert(pad);
        strcpy(pad, "GET / HTTP/1.1\r\nHost: x\r\nX-Pad: ");
        memset(pad + strlen(pad), 'a', 9000);
        strcpy(pad + strlen(pad), "\r\n\r\n");
        csend(&c, pad, strlen(pad));
        recv_resp(&c, 0, &r);
        assert(r.code == 400);
        free_resp(&r);
        free(pad);
        reconnect(&c, root);
        size_t huge = 100 * 1024;
        char *bigpad = malloc(huge + 64); // a 100 KB header line
        assert(bigpad);
        int bpl = snprintf(bigpad, 64, "GET / HTTP/1.1\r\nHost: x\r\nX-Huge: ");
        memset(bigpad + bpl, 'a', huge);
        memcpy(bigpad + bpl + huge, "\r\n\r\n", 4);
        csend_try(&c, bigpad, (size_t)bpl + huge + 4);
        assert(try_resp(&c, 0, &r));
        assert(r.code == 400);
        free_resp(&r);
        free(bigpad);
        reconnect(&c, root);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }

    { // truncated body, then a fresh connection still works
        const char *raw = "PUT /trunc.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\nshort";
        csend(&c, raw, strlen(raw));
        close(c.fd);
        memset(&c, 0, sizeof c);
        int pr[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pr));
        dav_start(pr[0], root);
        c.fd = pr[1];
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }

    usleep(300000); // let the truncated connection's thread finish
    { // worker cap: saturating connections, the excess is refused at once
        int extra[20];
        for (int i = 0; i < 20; i++) {
            int pr[2];
            assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pr));
            dav_start(pr[0], root);
            extra[i] = pr[1];
        }
        char ch;
        assert(read(extra[19], &ch, 1) == 0); // refused: EOF, not a hang
        for (int i = 0; i < 20; i++) close(extra[i]);
        usleep(300000);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }

    { // 40 connections at once: every one is answered or cleanly refused, server survives
        usleep(300000); // let any earlier closed connections release their workers
        enum { NC = 40 };
        int extra[NC];
        Cli hc[NC];
        for (int i = 0; i < NC; i++) {
            int pr[2];
            assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pr));
            dav_start(pr[0], root);
            extra[i] = pr[1];
            memset(&hc[i], 0, sizeof hc[i]);
            hc[i].fd = pr[1];
            const char *req = "OPTIONS / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n";
            csend_try(&hc[i], req, strlen(req));
        }
        int answered = 0, refused = 0;
        for (int i = 0; i < NC; i++) {
            if (try_resp(&hc[i], 0, &r)) {
                assert(r.code == 200);
                free_resp(&r);
                answered++;
            } else {
                refused++;
            }
        }
        assert(answered > 0 && refused > 0 && answered + refused == NC);
        for (int i = 0; i < NC; i++) close(extra[i]);
        usleep(600000);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }

    { // several shares: the root lists one folder per share, each request stays in its share
        char dira[1024], dirb[1024], path[1024], linkp[1024], tgt[1024], spec[3072];
        snprintf(dira, sizeof dira, "%s/multi-a", base);
        snprintf(dirb, sizeof dirb, "%s/multi-b", base);
        host_dir(dira);
        host_dir(dirb);
        snprintf(path, sizeof path, "%s/a.txt", dira);
        host_file(path, "AAA");
        snprintf(path, sizeof path, "%s/b.txt", dirb);
        host_file(path, "BBB");
        snprintf(spec, sizeof spec, "Alpha=%s:Beta=%s", dira, dirb);
        assert(dav_shares_set(""));
        reconnect(&c, NULL); // one pooled socket across every layout change
        expect(&c, "GET", "/a.txt", 0, 0, 404);
        assert(dav_shares_set(dira));
        expect(&c, "GET", "/a.txt", 0, 0, 200);
        assert(dav_shares_set(spec));
        expect(&c, "GET", "/a.txt", 0, 0, 404);
        expect(&c, "GET", "/Alpha/a.txt", 0, 0, 200);
        expect(&c, "GET", "/Beta/b.txt", 0, 0, 200);
        assert(dav_shares_set(dirb));
        expect(&c, "GET", "/Alpha/a.txt", 0, 0, 404);
        expect(&c, "GET", "/b.txt", 0, 0, 200);
        expect(&c, "GET", "/Beta/b.txt", 0, 0, 404);
        assert(dav_shares_set(""));
        expect(&c, "GET", "/b.txt", 0, 0, 404);
        reconnect(&c, spec);
        char *batch2 = drop_stage(items, 1);
        assert(batch2 && batch2[7] == '\n');
        batch2[7] = 0;
        char dropurl[128];
        snprintf(dropurl, sizeof dropurl, "/_drop/%s/outside.txt", batch2);
        r = do_req(&c, "GET", dropurl, 0, 0, 0); // drop staging still wins over the shares
        assert(r.code == 200 && !strcmp(r.body, "SECRET"));
        free_resp(&r);
        expect(&c, "DELETE", dropurl, 0, 0, 403);
        drop_done(batch2);
        free(batch2);
        r = do_req_body(&c, "PROPFIND", "/", "Depth: 1\r\n", 0);
        assert(r.code == 207 && strstr(r.body, "<D:href>/Alpha/</D:href>") && strstr(r.body, "<D:href>/Beta/</D:href>"));
        assert(strstr(r.body, "<D:displayname>Alpha</D:displayname>") && strstr(r.body, "<D:displayname>Beta</D:displayname>"));
        free_resp(&r);
        r = do_req_body(&c, "PROPFIND", "/_mac/", "Depth: 1\r\n", 0); // the other name of the root, with several shares
        assert(r.code == 207 && strstr(r.body, "<D:href>/_mac/</D:href>") && strstr(r.body, "<D:href>/_mac/Alpha/</D:href>"));
        assert(!strstr(r.body, "<D:href>/</D:href>") && !strstr(r.body, "<D:href>/Alpha/"));
        free_resp(&r);
        r = do_req_body(&c, "PROPFIND", "/", "Depth: 0\r\n", 0);
        assert(r.code == 207 && !strstr(r.body, "/Alpha/"));
        free_resp(&r);
        r = do_req(&c, "GET", "/", 0, 0, 0);
        assert(r.code == 200 && strstr(r.body, "href=\"/Alpha/\"") && strstr(r.body, "href=\"/Beta/\""));
        free_resp(&r);
        r = do_req(&c, "GET", "/Alpha/a.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "AAA"));
        free_resp(&r);
        r = do_req(&c, "GET", "/Beta/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "BBB"));
        free_resp(&r);
        r = do_req(&c, "GET", "/alpha/a.txt", 0, 0, 0); // share names match like APFS/Windows: no case
        assert(r.code == 200 && !strcmp(r.body, "AAA"));
        free_resp(&r);
        expect(&c, "GET", "/Alpha/b.txt", 0, 0, 404);
        expect(&c, "GET", "/Beta/a.txt", 0, 0, 404);
        expect(&c, "GET", "/Gamma/a.txt", 0, 0, 404);
        expect(&c, "PUT", "/Alpha/new.txt", 0, "new-a", 201);
        expect(&c, "PUT", "/Beta/new.txt", 0, "new-b", 201);
        r = do_req(&c, "GET", "/Alpha/new.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "new-a"));
        free_resp(&r);
        r = do_req(&c, "GET", "/Beta/new.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "new-b"));
        free_resp(&r);
        rejected_put(&c, "/atroot.txt", 0, "x", 404); // no share by that name: the virtual root is not a folder
        reconnect(&c, spec);
        rejected_put(&c, "/", 0, "x", 405);
        reconnect(&c, spec);
        expect(&c, "DELETE", "/", 0, 0, 403);
        expect(&c, "DELETE", "/Alpha", 0, 0, 403);
        expect(&c, "MKCOL", "/Gamma", 0, 0, 404);
        expect(&c, "MKCOL", "/Alpha/newdir", 0, 0, 201);
        r = do_req(&c, "GET", "/Alpha", 0, 0, 0);
        assert(r.code == 200 && strstr(r.body, "href=\"/Alpha/a.txt\""));
        free_resp(&r);
        r = do_req_body(&c, "PROPFIND", "/Alpha", "Depth: 1\r\n", 0);
        assert(r.code == 207 && strstr(r.body, "/Alpha/a.txt") && !strstr(r.body, "/Beta/"));
        free_resp(&r);
        expect(&c, "MOVE", "/Alpha/a.txt", "Destination: /Beta/a.txt\r\n", 0, 403);
        expect(&c, "COPY", "/Alpha/a.txt", "Destination: /Beta/copied.txt\r\n", 0, 403);
        r = do_req(&c, "GET", "/Alpha/a.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "AAA"));
        free_resp(&r);
        expect(&c, "MOVE", "/Alpha/a.txt", "Destination: /Alpha/moved.txt\r\n", 0, 201);
        expect(&c, "GET", "/Alpha/a.txt", 0, 0, 404);
        expect(&c, "COPY", "/Alpha/moved.txt", "Destination: http://10.0.2.2/Alpha/copied.txt\r\n", 0, 201);
        expect(&c, "MOVE", "/Alpha/copied.txt", "Destination: /moved.txt\r\n", 0, 403);
        expect(&c, "MOVE", "/Alpha/copied.txt", "Destination: /Beta/moved.txt\r\n", 0, 403);
        r = do_req_body(&c, "LOCK", "/Alpha/moved.txt", "Depth: 0\r\n",
                        "<?xml version=\"1.0\"?><D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/></D:lockscope>"
                        "<D:locktype><D:write/></D:locktype><D:owner>me</D:owner></D:lockinfo>");
        assert(r.code == 200 && strstr(r.body, "/Alpha/moved.txt"));
        free_resp(&r);
        expect(&c, "UNLOCK", "/Alpha/moved.txt", "Lock-Token: <opaquelocktoken:test>\r\n", 0, 204);

        snprintf(path, sizeof path, "%s/inside-a.txt", dira);
        host_file(path, "IN-A");
        snprintf(linkp, sizeof linkp, "%s/escapelink", dira);
        assert(!symlink("../outside.txt", linkp));
        snprintf(linkp, sizeof linkp, "%s/crosslink", dira);
        assert(!symlink("../multi-b/b.txt", linkp)); // into the other share: still outside this one
        snprintf(linkp, sizeof linkp, "%s/goodlink", dira);
        assert(!symlink("inside-a.txt", linkp));
        snprintf(tgt, sizeof tgt, "%s/b.txt", dirb);
        snprintf(linkp, sizeof linkp, "%s/abslink", dira);
        assert(!symlink(tgt, linkp));
        snprintf(linkp, sizeof linkp, "%s/dirlink", dira);
        assert(!symlink("../multi-b", linkp));
        expect(&c, "GET", "/Alpha/escapelink", 0, 0, 403);
        expect(&c, "GET", "/Alpha/crosslink", 0, 0, 403);
        expect(&c, "GET", "/Alpha/abslink", 0, 0, 403);
        r = do_req(&c, "GET", "/Alpha/goodlink", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "IN-A"));
        free_resp(&r);
        expect(&c, "GET", "/Alpha/dirlink/b.txt", 0, 0, 403);
        expect(&c, "GET", "/Alpha/../Beta/b.txt", 0, 0, 403);
        expect(&c, "GET", "/%2e%2e/Beta/b.txt", 0, 0, 403);
        expect(&c, "GET", "/Alpha/%2e%2e/Beta/b.txt", 0, 0, 403);
        expect(&c, "GET", "/Beta/../Alpha/moved.txt", 0, 0, 403);
        r = do_req(&c, "GET", "/Alpha", 0, 0, 0);
        assert(r.code == 200 && !strstr(r.body, "escapelink") && !strstr(r.body, "crosslink") && !strstr(r.body, "abslink"));
        free_resp(&r);
        r = do_req_body(&c, "PROPFIND", "/Alpha", "Depth: 1\r\n", 0);
        assert(r.code == 207 && !strstr(r.body, "escapelink") && !strstr(r.body, "dirlink"));
        free_resp(&r);
        rejected_put(&c, "/Alpha/escapelink", 0, "evil", 403);
        reconnect(&c, spec);
        rejected_put(&c, "/Alpha/dirlink/b.txt", 0, "evil", 403);
        reconnect(&c, spec);
        expect(&c, "DELETE", "/Alpha/escapelink", 0, 0, 403);
        FILE *of = fopen(outside, "r");
        char obuf[32] = {0};
        assert(of && fread(obuf, 1, sizeof obuf - 1, of) == 6 && !fclose(of) && !strcmp(obuf, "SECRET"));
        r = do_req(&c, "GET", "/Beta/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "BBB"));
        free_resp(&r);
        snprintf(path, sizeof path, "%s/sub", dira);
        host_dir(path);
        snprintf(path, sizeof path, "%s/target.txt", dira);
        host_file(path, "TGT");
        snprintf(linkp, sizeof linkp, "%s/sub/rel", dira);
        assert(!symlink("../target.txt", linkp));
        r = do_req(&c, "GET", "/Alpha/sub/rel", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "TGT"));
        free_resp(&r);
        expect(&c, "MOVE", "/Alpha/sub/rel", "Destination: /Alpha/rel\r\n", 0, 403);
        r = do_req(&c, "GET", "/Alpha/sub/rel", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "TGT"));
        free_resp(&r);
    }

    { // name clashes gain ' 2', case-insensitively; _drop stays reserved for staging
        char parent[1024], d1[1024], d2[1024], da[1024], db[1024], dc[1024], dd[1024], path[1024], spec[4096];
        snprintf(parent, sizeof parent, "%s/clash-a", base);
        host_dir(parent);
        snprintf(d1, sizeof d1, "%s/docs", parent);
        host_dir(d1);
        snprintf(parent, sizeof parent, "%s/clash-b", base);
        host_dir(parent);
        snprintf(d2, sizeof d2, "%s/docs", parent);
        host_dir(d2);
        snprintf(path, sizeof path, "%s/same.txt", d1);
        host_file(path, "ONE");
        snprintf(path, sizeof path, "%s/same.txt", d2);
        host_file(path, "TWO");
        snprintf(spec, sizeof spec, "%s:%s", d1, d2);
        reconnect(&c, spec);
        r = do_req_body(&c, "PROPFIND", "/", "Depth: 1\r\n", 0);
        assert(r.code == 207 && strstr(r.body, "<D:href>/docs/</D:href>") && strstr(r.body, "<D:href>/docs%202/</D:href>"));
        assert(strstr(r.body, "<D:displayname>docs 2</D:displayname>"));
        free_resp(&r);
        r = do_req(&c, "GET", "/docs/same.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "ONE"));
        free_resp(&r);
        r = do_req(&c, "GET", "/docs%202/same.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "TWO"));
        free_resp(&r);
        expect(&c, "PUT", "/docs%202/only-two.txt", 0, "2", 201);
        expect(&c, "GET", "/docs/only-two.txt", 0, 0, 404);
        snprintf(da, sizeof da, "%s/explicit-a", base);
        snprintf(db, sizeof db, "%s/explicit-b", base);
        snprintf(dc, sizeof dc, "%s/explicit-c", base);
        snprintf(dd, sizeof dd, "%s/explicit-d", base);
        host_dir(da);
        host_dir(db);
        host_dir(dc);
        host_dir(dd);
        snprintf(path, sizeof path, "%s/marker.txt", da);
        host_file(path, "A");
        snprintf(path, sizeof path, "%s/marker.txt", db);
        host_file(path, "B");
        snprintf(path, sizeof path, "%s/marker.txt", dc);
        host_file(path, "C");
        snprintf(path, sizeof path, "%s/marker.txt", dd);
        host_file(path, "D");
        snprintf(spec, sizeof spec, "Same=%s:same=%s:_drop=%s:My Docs=%s", da, db, dc, dd);
        reconnect(&c, spec);
        r = do_req_body(&c, "PROPFIND", "/", "Depth: 1\r\n", 0);
        assert(r.code == 207 && strstr(r.body, "<D:href>/Same/</D:href>") && strstr(r.body, "<D:href>/same%202/</D:href>"));
        assert(strstr(r.body, "<D:href>/_drop%202/</D:href>") && strstr(r.body, "<D:href>/My%20Docs/</D:href>"));
        free_resp(&r);
        r = do_req(&c, "GET", "/Same/marker.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "A"));
        free_resp(&r);
        r = do_req(&c, "GET", "/same%202/marker.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "GET", "/_drop%202/marker.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "C"));
        free_resp(&r);
        r = do_req(&c, "GET", "/My%20Docs/marker.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "D"));
        free_resp(&r);
        expect(&c, "GET", "/_drop/marker.txt", 0, 0, 404); // staging, not the share named _drop
        snprintf(spec, sizeof spec, "Only=%s", da); // one share stays at the root, name or not
        reconnect(&c, spec);
        r = do_req(&c, "GET", "/marker.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "A"));
        free_resp(&r);
        expect(&c, "GET", "/Only/marker.txt", 0, 0, 404);
        { // _out is reserved for uploads even in single-share mode: a real top-level _out there is shadowed, like _drop
            char od[1024], op[1024];
            snprintf(od, sizeof od, "%s/_out", da);
            host_dir(od);
            snprintf(op, sizeof op, "%s/marker.txt", od);
            host_file(op, "REALOUT");
            expect(&c, "GET", "/_out", 0, 0, 403);
            expect(&c, "GET", "/_out/marker.txt", 0, 0, 403);
            expect(&c, "GET", "/_out/abcdef12", 0, 0, 403);
            FILE *rf = fopen(op, "r");
            char rb[16] = {0};
            assert(rf && fread(rb, 1, sizeof rb - 1, rf) == 7 && !strcmp(rb, "REALOUT") && !fclose(rf));
        }
    }


    { // suspend pause: nothing is served and no file changes until dav_pause(0)
        char stopped_path[1200], streamed_path[1200];
        snprintf(stopped_path, sizeof stopped_path, "%s/paused.txt", root);
        snprintf(streamed_path, sizeof streamed_path, "%s/streamed.txt", root);
        reconnect(&c, root);
        dav_pause(1);
        send_req(&c, "PUT", "/paused.txt", 0, "data", 4);
        struct pollfd pf = {c.fd, POLLIN, 0};
        assert(poll(&pf, 1, 300) == 0); // no response while paused
        assert(access(stopped_path, F_OK) != 0);
        dav_pause(0);
        recv_resp(&c, 0, &r);
        assert(r.code == 201);
        free_resp(&r);
        FILE *fp = fopen(stopped_path, "r");
        char buf[16] = {0};
        assert(fp && fread(buf, 1, sizeof buf, fp) == 4 && !strcmp(buf, "data"));
        assert(!fclose(fp));
        reconnect(&c, root); // a PUT already streaming stops before its rename, not just its reply
        const char *hdr = "PUT /streamed.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 8\r\n\r\nabcd";
        csend(&c, hdr, strlen(hdr));
        usleep(150000); // the server has taken the headers and the first bytes
        dav_pause(1);
        csend(&c, "efgh", 4);
        pf = (struct pollfd){c.fd, POLLIN, 0};
        assert(poll(&pf, 1, 300) == 0);
        assert(access(streamed_path, F_OK) != 0);
        dav_pause(0);
        recv_resp(&c, 0, &r);
        assert(r.code == 201);
        free_resp(&r);
        fp = fopen(streamed_path, "r");
        memset(buf, 0, sizeof buf);
        assert(fp && fread(buf, 1, sizeof buf, fp) == 8 && !strcmp(buf, "abcdefgh"));
        assert(!fclose(fp));
    }
    { // 100 MB through PUT/GET, with ranges at the start, middle and end
        reconnect(&c, root);
        const size_t big100 = 100 * 1024 * 1024;
        put_big(&c, "/big100.bin", big100);
        assert(head_len(&c, "/big100.bin") == big100);
        {
            char p[1100];
            struct stat bst;
            snprintf(p, sizeof p, "%s/big100.bin", root);
            assert(!stat(p, &bst) && (size_t)bst.st_size == big100);
        }
        get_big(&c, "/big100.bin", big100);
        check_big_slice(&c, "/big100.bin", "Range: bytes=0-99\r\n", 0, 100, big100);
        check_big_slice(&c, "/big100.bin", "Range: bytes=52428800-52428899\r\n", 52428800, 100, big100);
        {
            char rng[128];
            snprintf(rng, sizeof rng, "Range: bytes=%zu-%zu\r\n", big100 - 100, big100 - 1);
            check_big_slice(&c, "/big100.bin", rng, big100 - 100, 100, big100);
            snprintf(rng, sizeof rng, "Range: bytes=%zu-%zu\r\n", big100 - 1, big100 - 1);
            check_big_slice(&c, "/big100.bin", rng, big100 - 1, 1, big100);
            snprintf(rng, sizeof rng, "Range: bytes=%zu-\r\n", big100 - 600);
            check_big_slice(&c, "/big100.bin", rng, big100 - 600, 600, big100);
            snprintf(rng, sizeof rng, "Range: bytes=%zu-9999999999\r\n", big100 - 10);
            check_big_slice(&c, "/big100.bin", rng, big100 - 10, 10, big100);
            snprintf(rng, sizeof rng, "Range: bytes=-%zu\r\n", (size_t)1024 * 1024);
            check_big_slice(&c, "/big100.bin", rng, big100 - 1024 * 1024, 1024 * 1024, big100);
            snprintf(rng, sizeof rng, "Range: bytes=%zu-%zu\r\n", big100, big100 + 99);
            r = do_req(&c, "GET", "/big100.bin", rng, 0, 0);
            assert(r.code == 416);
            free_resp(&r);
            snprintf(rng, sizeof rng, "Range: bytes=%zu-\r\n", big100);
            r = do_req(&c, "GET", "/big100.bin", rng, 0, 0);
            assert(r.code == 416);
            free_resp(&r);
        }
        r = do_req(&c, "GET", "/big100.bin", "Range: bytes=0-9,20-29\r\n", 0, 0);
        assert(r.code == 416);
        free_resp(&r);
        r = do_req(&c, "GET", "/big100.bin", "Range: bytes=100-99\r\n", 0, 0);
        assert(r.code == 416);
        free_resp(&r);
        r = do_req(&c, "HEAD", "/big100.bin", "Range: bytes=0-99\r\n", 0, 0);
        assert(r.code == 206 && hval(r.hdr, "Content-Length", v, sizeof v) && atoi(v) == 100);
        assert(hval(r.hdr, "Content-Range", v, sizeof v) && !strcmp(v, "bytes 0-99/104857600"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/big100.bin", "Destination: /big100copy.bin\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        assert(head_len(&c, "/big100copy.bin") == big100);
        check_big_slice(&c, "/big100copy.bin", "Range: bytes=0-99\r\n", 0, 100, big100);
        {
            char rng[128];
            snprintf(rng, sizeof rng, "Range: bytes=%zu-%zu\r\n", big100 - 100, big100 - 1);
            check_big_slice(&c, "/big100copy.bin", rng, big100 - 100, 100, big100);
        }
        expect(&c, "DELETE", "/big100copy.bin", 0, 0, 204);
        expect(&c, "GET", "/big100copy.bin", 0, 0, 404);
        expect(&c, "PUT", "/big100.bin", 0, "tiny", 204);
        r = do_req(&c, "GET", "/big100.bin", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "tiny"));
        free_resp(&r);
        expect(&c, "DELETE", "/big100.bin", 0, 0, 204);
        expect(&c, "GET", "/big100.bin", 0, 0, 404);
    }

    { // Unicode and awkward names: é, CJK, spaces, #, %, +
        expect(&c, "MKCOL", "/uni", 0, 0, 201);
        expect(&c, "PUT", "/uni/%E6%97%A5%E6%9C%AC.txt", 0, "jp", 201);
        expect(&c, "PUT", "/uni/caf%C3%A9.txt", 0, "cafe2", 201);
        expect(&c, "PUT", "/uni/a%23b.txt", 0, "hash", 201);
        expect(&c, "PUT", "/uni/a%20b%20c.txt", 0, "spaces", 201);
        expect(&c, "PUT", "/uni/%E6%97%A5%E6%9C%AC%20caf%C3%A9%20%23%20x.txt", 0, "combo", 201);
        expect(&c, "PUT", "/uni/%23%20%23.txt", 0, "hashspace", 201);
        expect(&c, "PUT", "/uni/100%25.txt", 0, "percent", 201);
        expect(&c, "PUT", "/uni/a%2Bb.txt", 0, "plus", 201);
        r = do_req(&c, "GET", "/uni/%E6%97%A5%E6%9C%AC.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "jp"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/caf%C3%A9.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "cafe2"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/a%23b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "hash"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/a%20b%20c.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "spaces"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/%E6%97%A5%E6%9C%AC%20caf%C3%A9%20%23%20x.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "combo"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/%23%20%23.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "hashspace"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/100%25.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "percent"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/a+b.txt", 0, 0, 0); // a literal + in a path is not a space
        assert(r.code == 200 && !strcmp(r.body, "plus"));
        free_resp(&r);
        { // the names on disk are the decoded UTF-8 bytes, not the %-forms
            char hp[1400], hb[64] = {0};
            struct stat hst;
            snprintf(hp, sizeof hp, "%s/uni/\xe6\x97\xa5\xe6\x9c\xac.txt", root);
            FILE *hf = fopen(hp, "r");
            assert(hf && fread(hb, 1, sizeof hb - 1, hf) == 2 && !strcmp(hb, "jp") && !fclose(hf));
            snprintf(hp, sizeof hp, "%s/uni/a#b.txt", root);
            assert(!stat(hp, &hst) && hst.st_size == 4);
            snprintf(hp, sizeof hp, "%s/uni/a b c.txt", root);
            assert(!stat(hp, &hst) && hst.st_size == 6);
            snprintf(hp, sizeof hp, "%s/uni/%%E6%%97%%A5%%E6%%9C%%AC.txt", root);
            assert(stat(hp, &hst) != 0 && errno == ENOENT);
        }
        r = do_req_body(&c, "PROPFIND", "/uni", "Depth: 1\r\n",
                        "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:allprop/></D:propfind>");
        assert(r.code == 207);
        assert(strstr(r.body, "/uni/%E6%97%A5%E6%9C%AC.txt"));
        assert(strstr(r.body, "/uni/caf%C3%A9.txt"));
        assert(strstr(r.body, "/uni/a%23b.txt"));
        assert(strstr(r.body, "/uni/a%20b%20c.txt"));
        assert(strstr(r.body, "/uni/%E6%97%A5%E6%9C%AC%20caf%C3%A9%20%23%20x.txt"));
        assert(strstr(r.body, "/uni/%23%20%23.txt"));
        assert(strstr(r.body, "/uni/100%25.txt"));
        assert(strstr(r.body, "/uni/a%2Bb.txt"));
        assert(strstr(r.body, "\xe6\x97\xa5\xe6\x9c\xac.txt")); // displayname is raw UTF-8
        assert(strstr(r.body, "caf\xc3\xa9.txt"));
        assert(strstr(r.body, "a#b.txt"));
        assert(strstr(r.body, "a b c.txt"));
        assert(strstr(r.body, "\xe6\x97\xa5\xe6\x9c\xac caf\xc3\xa9 # x.txt"));
        assert(!strstr(r.body, "<D:href>/uni/a#b.txt</D:href>"));
        assert(!strstr(r.body, "<D:href>/uni/a b c.txt</D:href>"));
        free_resp(&r);
        r = do_req(&c, "GET", "/uni", 0, 0, 0); // the HTML listing encodes hrefs, shows raw names
        assert(r.code == 200);
        assert(strstr(r.body, "href=\"/uni/a%23b.txt\">a#b.txt"));
        assert(strstr(r.body, "href=\"/uni/%E6%97%A5%E6%9C%AC.txt\">"));
        assert(strstr(r.body, "href=\"/uni/a%20b%20c.txt\">a b c.txt"));
        free_resp(&r);
        expect(&c, "PUT", "/uni/%E6%97%A5%E6%9C%AC.txt", 0, "jp2", 204); // overwrite the same decoded name
        r = do_req(&c, "GET", "/uni/%E6%97%A5%E6%9C%AC.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "jp2"));
        free_resp(&r);
        r = do_req_body(&c, "PROPFIND", "/uni/%E6%97%A5%E6%9C%AC%20caf%C3%A9%20%23%20x.txt", "Depth: 0\r\n",
                        "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:prop><D:displayname/></D:prop></D:propfind>");
        assert(r.code == 207);
        assert(strstr(r.body, "<D:href>/uni/%E6%97%A5%E6%9C%AC%20caf%C3%A9%20%23%20x.txt</D:href>"));
        assert(strstr(r.body, "\xe6\x97\xa5\xe6\x9c\xac caf\xc3\xa9 # x.txt"));
        free_resp(&r);
        expect(&c, "MKCOL", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir", 0, 0, 201);
        expect(&c, "MKCOL", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir", 0, 0, 405);
        expect(&c, "PUT", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir/caf%C3%A9%20%23.txt", 0, "inner", 201);
        r = do_req(&c, "GET", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir/caf%C3%A9%20%23.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "inner"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir", "Destination: /unicopy\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/unicopy/caf%C3%A9%20%23.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "inner"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/uni/%E6%97%A5%E6%9C%AC.txt",
                   "Destination: /uni/moved-%E6%97%A5%E6%9C%AC.txt\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        expect(&c, "GET", "/uni/%E6%97%A5%E6%9C%AC.txt", 0, 0, 404);
        r = do_req(&c, "GET", "/uni/moved-%E6%97%A5%E6%9C%AC.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "jp2"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/uni/a%23b.txt",
                   "Destination: http://10.0.2.2/uni/copy%23%20%C3%A9.txt\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/uni/copy%23%20%C3%A9.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "hash"));
        free_resp(&r);
        expect(&c, "DELETE", "/uni/moved-%E6%97%A5%E6%9C%AC.txt", 0, 0, 204);
        expect(&c, "GET", "/uni/moved-%E6%97%A5%E6%9C%AC.txt", 0, 0, 404);
        expect(&c, "DELETE", "/uni/%E6%97%A5%E6%9C%AC%20%23%20dir", 0, 0, 204);
        expect(&c, "GET", "/unicopy/caf%C3%A9%20%23.txt", 0, 0, 200);
        expect(&c, "DELETE", "/unicopy", 0, 0, 204);
        expect(&c, "DELETE", "/uni", 0, 0, 204);
        expect(&c, "GET", "/uni/caf%C3%A9.txt", 0, 0, 404);
    }

    { // MOVE/COPY with Overwrite: T replaces, F refusal leaves both sides intact
        expect(&c, "MKCOL", "/ov", 0, 0, 201);
        expect(&c, "PUT", "/ov/src.txt", 0, "SRC", 201);
        expect(&c, "PUT", "/ov/dst.txt", 0, "DST", 201);
        r = do_req(&c, "COPY", "/ov/src.txt", "Destination: /ov/new.txt\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/new.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "SRC"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/src.txt", "Destination: /ov/dst.txt\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/dst.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "DST"));
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/src.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "SRC"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/src.txt", "Destination: /ov/dst.txt\r\nOverwrite: f\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/src.txt", "Destination: /ov/dst.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/dst.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "SRC"));
        free_resp(&r);
        expect(&c, "PUT", "/ov/other.txt", 0, "OTHER", 201);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /ov/dst.txt\r\n", 0, 0); // no Overwrite header defaults to T
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/dst.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "OTHER"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /ov/other.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "MOVE", "/ov/other.txt", "Destination: /ov/other.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/other.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "OTHER"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/nope.txt", "Destination: /ov/x.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 404);
        free_resp(&r);
        expect(&c, "GET", "/ov/x.txt", 0, 0, 404);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /ov/nope/x.txt\r\n", 0, 0);
        assert(r.code == 409);
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/other.txt", 0, 0, 0);
        assert(r.code == 400);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/other.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "OTHER"));
        free_resp(&r);
        expect(&c, "MKCOL", "/ov/folddst", 0, 0, 201);
        expect(&c, "PUT", "/ov/folddst/inside.txt", 0, "INSIDE", 201);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /ov/folddst\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/folddst/inside.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "INSIDE"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/other.txt", "Destination: /ov/folddst/\r\nOverwrite: T\r\n", 0, 0); // trailing slash on the destination
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/folddst", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "OTHER"));
        free_resp(&r);
        expect(&c, "GET", "/ov/folddst/inside.txt", 0, 0, 404);
        expect(&c, "MKCOL", "/ov/tree", 0, 0, 201);
        expect(&c, "MKCOL", "/ov/tree/sub", 0, 0, 201);
        expect(&c, "PUT", "/ov/tree/a.txt", 0, "A", 201);
        expect(&c, "PUT", "/ov/tree/sub/b.txt", 0, "B", 201);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/tree2\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/tree2/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/tree2\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/tree2/a.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "A"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/tree2\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/tree2/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Depth: 0\r\nDestination: /ov/tree0\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        expect(&c, "GET", "/ov/tree0/a.txt", 0, 0, 404);
        r = do_req_body(&c, "PROPFIND", "/ov/tree0", "Depth: 0\r\n",
                        "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\"><D:prop><D:resourcetype/></D:prop></D:propfind>");
        assert(r.code == 207 && strstr(r.body, "<D:collection/>"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/tree/sub/copy\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        expect(&c, "GET", "/ov/tree/sub/copy", 0, 0, 404);
        r = do_req(&c, "GET", "/ov/tree/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/other.txt\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/other.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "OTHER"));
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/tree", "Destination: /ov/other.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/other.txt/a.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "A"));
        free_resp(&r);
        expect(&c, "DELETE", "/ov/other.txt", 0, 0, 204); // other.txt is a folder tree now
        expect(&c, "PUT", "/ov/mvsrc.txt", 0, "MV", 201);
        expect(&c, "PUT", "/ov/mvdst.txt", 0, "MVDST", 201);
        r = do_req(&c, "MOVE", "/ov/mvsrc.txt", "Destination: /ov/mvnew.txt\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        expect(&c, "GET", "/ov/mvsrc.txt", 0, 0, 404);
        r = do_req(&c, "MOVE", "/ov/mvnew.txt", "Destination: /ov/mvdst.txt\r\nOverwrite: F\r\n", 0, 0);
        assert(r.code == 412);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/mvnew.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "MV"));
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/mvdst.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "MVDST"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/ov/mvnew.txt", "Destination: /ov/mvdst.txt\r\nOverwrite: t\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        expect(&c, "GET", "/ov/mvnew.txt", 0, 0, 404);
        r = do_req(&c, "GET", "/ov/mvdst.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "MV"));
        free_resp(&r);
        expect(&c, "PUT", "/ov/mvfile.txt", 0, "FV", 201);
        r = do_req(&c, "MOVE", "/ov/tree", "Destination: /ov/mvfile.txt\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        expect(&c, "GET", "/ov/tree", 0, 0, 404);
        r = do_req(&c, "GET", "/ov/mvfile.txt/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        expect(&c, "MKCOL", "/ov/mvfld", 0, 0, 201);
        expect(&c, "PUT", "/ov/mvfld/inside.txt", 0, "IN", 201);
        r = do_req(&c, "MOVE", "/ov/mvdst.txt", "Destination: /ov/mvfld\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 204);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/mvfld", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "MV"));
        free_resp(&r);
        expect(&c, "GET", "/ov/mvfld/inside.txt", 0, 0, 404);
        r = do_req(&c, "MOVE", "/ov/mvfile.txt", "Destination: /ov/mvdir\r\n", 0, 0);
        assert(r.code == 201);
        free_resp(&r);
        r = do_req(&c, "GET", "/ov/mvdir/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/ov/mvdir", "Destination: /ov/mvdir/sub/moved\r\nOverwrite: T\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        expect(&c, "GET", "/ov/mvdir/sub/moved", 0, 0, 404);
        r = do_req(&c, "GET", "/ov/mvdir/sub/b.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "B"));
        free_resp(&r);
        r = do_req(&c, "MOVE", "/ov/mvdir", "Destination: /nope/x\r\n", 0, 0);
        assert(r.code == 409);
        free_resp(&r);
        r = do_req(&c, "MOVE", "/ov/mvdir", 0, 0, 0);
        assert(r.code == 400);
        free_resp(&r);
        r = do_req(&c, "COPY", "/ov/mvdir/a.txt", "Destination: /ov/x.txt\r\nOverwrite: X\r\n", 0, 0);
        assert(r.code == 400);
        free_resp(&r);
        reconnect(&c, root); // a bad header closes the connection
        r = do_req(&c, "GET", "/ov/mvdir/a.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "A"));
        free_resp(&r);
        expect(&c, "DELETE", "/ov", 0, 0, 204);
        expect(&c, "GET", "/ov/mvdir/a.txt", 0, 0, 404);
    }

    { // DELETE of folders, empty and not, with links inside not followed
        expect(&c, "MKCOL", "/deltree", 0, 0, 201);
        expect(&c, "MKCOL", "/deltree/sub", 0, 0, 201);
        expect(&c, "MKCOL", "/deltree/sub/deep", 0, 0, 201);
        expect(&c, "PUT", "/deltree/a.txt", 0, "A", 201);
        expect(&c, "PUT", "/deltree/sub/b.txt", 0, "B", 201);
        expect(&c, "PUT", "/deltree/sub/deep/c.txt", 0, "C", 201);
        expect(&c, "PUT", "/deltree/sub/%E6%97%A5%E6%9C%AC%20%23.txt", 0, "U", 201);
        expect(&c, "DELETE", "/deltree/sub/deep/c.txt", 0, 0, 204);
        expect(&c, "GET", "/deltree/sub/deep/c.txt", 0, 0, 404);
        expect(&c, "GET", "/deltree/sub", 0, 0, 200);
        expect(&c, "DELETE", "/deltree", 0, 0, 204);
        expect(&c, "GET", "/deltree", 0, 0, 404);
        expect(&c, "GET", "/deltree/sub/b.txt", 0, 0, 404);
        {
            char p[1100];
            struct stat dst;
            snprintf(p, sizeof p, "%s/deltree", root);
            assert(stat(p, &dst) != 0 && errno == ENOENT);
        }
        expect(&c, "DELETE", "/deltree", 0, 0, 404);
        expect(&c, "MKCOL", "/delempty", 0, 0, 201);
        expect(&c, "DELETE", "/delempty", 0, 0, 204);
        expect(&c, "GET", "/delempty", 0, 0, 404);
        expect(&c, "DELETE", "/delempty", 0, 0, 404);
        expect(&c, "MKCOL", "/delslash", 0, 0, 201);
        expect(&c, "PUT", "/delslash/f.txt", 0, "F", 201);
        expect(&c, "DELETE", "/delslash/", 0, 0, 204);
        expect(&c, "GET", "/delslash", 0, 0, 404);
        expect(&c, "PUT", "/keep.txt", 0, "KEEP", 201);
        expect(&c, "MKCOL", "/keepdir", 0, 0, 201);
        expect(&c, "PUT", "/keepdir/inner.txt", 0, "INNER", 201);
        expect(&c, "MKCOL", "/dellink", 0, 0, 201);
        expect(&c, "PUT", "/dellink/real.txt", 0, "REAL", 201);
        {
            char lp[1100];
            snprintf(lp, sizeof lp, "%s/dellink/escapelink", root);
            assert(!symlink("../keep.txt", lp));
            snprintf(lp, sizeof lp, "%s/dellink/dirlink", root);
            assert(!symlink("../keepdir", lp));
        }
        expect(&c, "DELETE", "/dellink", 0, 0, 204);
        expect(&c, "GET", "/dellink/real.txt", 0, 0, 404);
        r = do_req(&c, "GET", "/keep.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "KEEP"));
        free_resp(&r);
        r = do_req(&c, "GET", "/keepdir/inner.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "INNER"));
        free_resp(&r);
        expect(&c, "DELETE", "/keep.txt", 0, 0, 204);
        expect(&c, "DELETE", "/keepdir", 0, 0, 204);
        r = do_req(&c, "DELETE", "/", 0, 0, 0); // the share root itself cannot be deleted
        assert(r.code == 403);
        free_resp(&r);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
        expect(&c, "DELETE", "/no/such", 0, 0, 404);
    }

    { // the read-only drop folder: reads and ranges work, every write is refused and changes nothing
        char sp1[1200], sp2[1200], spdir[1200], spinner[1400];
        snprintf(sp1, sizeof sp1, "%s/stage-plain.txt", base);
        FILE *hf = fopen(sp1, "w");
        assert(hf && fputs("STAGED", hf) > 0 && !fclose(hf));
        snprintf(sp2, sizeof sp2, "%s/\xe6\x97\xa5\xe6\x9c\xac # x.txt", base);
        hf = fopen(sp2, "w");
        assert(hf && fputs("JPSTAGED", hf) > 0 && !fclose(hf));
        snprintf(spdir, sizeof spdir, "%s/staged dir", base);
        assert(!mkdir(spdir, 0777));
        snprintf(spinner, sizeof spinner, "%s/inner #.txt", spdir);
        hf = fopen(spinner, "w");
        assert(hf && fputs("INNERSTAGED", hf) > 0 && !fclose(hf));
        const char *items2[] = {sp1, sp2, spdir};
        char *batch2 = drop_stage(items2, 3);
        assert(batch2 && batch2[7] == '\n');
        batch2[7] = 0;
        char id[16];
        snprintf(id, sizeof id, "%s", batch2);
        free(batch2);
        char db[128], u1[512], u2[512], u3[512], du[512];
        snprintf(db, sizeof db, "/_drop/%s", id);
        snprintf(u1, sizeof u1, "%s/stage-plain.txt", db);
        snprintf(u2, sizeof u2, "%s/%%E6%%97%%A5%%E6%%9C%%AC%%20%%23%%20x.txt", db);
        snprintf(du, sizeof du, "%s/staged%%20dir", db);
        snprintf(u3, sizeof u3, "%s/inner%%20%%23.txt", du);
        r = do_req(&c, "GET", u1, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "STAGED"));
        free_resp(&r);
        r = do_req(&c, "GET", u2, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "JPSTAGED"));
        free_resp(&r);
        r = do_req(&c, "GET", u3, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "INNERSTAGED"));
        free_resp(&r);
        r = do_req(&c, "HEAD", u1, 0, 0, 0);
        assert(r.code == 200 && hval(r.hdr, "Content-Length", v, sizeof v) && atoi(v) == 6);
        free_resp(&r);
        r = do_req(&c, "GET", u1, "Range: bytes=0-2\r\n", 0, 0);
        assert(r.code == 206 && !strcmp(r.body, "STA"));
        assert(hval(r.hdr, "Content-Range", v, sizeof v) && !strcmp(v, "bytes 0-2/6"));
        free_resp(&r);
        r = do_req(&c, "PROPFIND", db, "Depth: 1\r\n", 0, 0);
        assert(r.code == 207);
        assert(strstr(r.body, u1));
        assert(strstr(r.body, u2));
        assert(strstr(r.body, du));
        free_resp(&r);
        r = do_req(&c, "PROPFIND", du, "Depth: 1\r\n", 0, 0);
        assert(r.code == 207 && strstr(r.body, u3));
        free_resp(&r);
        r = do_req(&c, "GET", db, 0, 0, 0);
        assert(r.code == 200 && strstr(r.body, u2) && strstr(r.body, "\xe6\x97\xa5\xe6\x9c\xac # x.txt"));
        free_resp(&r);
        {
            char uu[512];
            snprintf(uu, sizeof uu, "/_DROP/%s/stage-plain.txt", id);
            r = do_req(&c, "GET", uu, 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "STAGED"));
            free_resp(&r);
            r = do_req(&c, "OPTIONS", uu, 0, 0, 0);
            assert(r.code == 200);
            free_resp(&r);
        }
        expect(&c, "PUT", u1, 0, "", 403);
        r = do_req(&c, "GET", u1, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "STAGED"));
        free_resp(&r);
        {
            char ev[512];
            snprintf(ev, sizeof ev, "%s/evil.txt", db);
            expect(&c, "PUT", ev, 0, "", 403);
            expect(&c, "GET", ev, 0, 0, 404);
            snprintf(ev, sizeof ev, "%s/evildir", db);
            expect(&c, "MKCOL", ev, 0, 0, 403);
            expect(&c, "GET", ev, 0, 0, 404);
        }
        expect(&c, "PUT", "/_drop/evilroot.txt", 0, "", 403);
        expect(&c, "GET", "/_drop/evilroot.txt", 0, 0, 404);
        {
            char ev[512];
            snprintf(ev, sizeof ev, "/_DROP/%s/evil2.txt", id);
            expect(&c, "PUT", ev, 0, "", 403);
            expect(&c, "GET", ev, 0, 0, 404);
        }
        expect(&c, "DELETE", u1, 0, 0, 403);
        expect(&c, "DELETE", db, 0, 0, 403);
        expect(&c, "DELETE", "/_drop", 0, 0, 403);
        r = do_req(&c, "GET", u1, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "STAGED"));
        free_resp(&r);
        expect(&c, "UNLOCK", u1, "Lock-Token: <opaquelocktoken:x>\r\n", "", 403);
        r = do_req(&c, "MOVE", u1, "Destination: /stolen-drop.txt\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        expect(&c, "GET", "/stolen-drop.txt", 0, 0, 404);
        r = do_req(&c, "COPY", u1, "Destination: /copied-drop.txt\r\n", 0, 0);
        assert(r.code == 403);
        free_resp(&r);
        expect(&c, "GET", "/copied-drop.txt", 0, 0, 404);
        r = do_req(&c, "GET", u1, 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "STAGED"));
        free_resp(&r);
        expect(&c, "PUT", "/drop-src.txt", 0, "SHARED", 201);
        {
            char dd[512], dh[640];
            snprintf(dd, sizeof dd, "%s/stolen.txt", db);
            snprintf(dh, sizeof dh, "Destination: %s\r\nOverwrite: T\r\n", dd);
            r = do_req(&c, "MOVE", "/drop-src.txt", dh, 0, 0);
            assert(r.code == 403);
            free_resp(&r);
            expect(&c, "GET", dd, 0, 0, 404);
            snprintf(dd, sizeof dd, "%s/stolen2.txt", db);
            snprintf(dh, sizeof dh, "Destination: http://10.0.2.2%s\r\n", dd);
            r = do_req(&c, "COPY", "/drop-src.txt", dh, 0, 0);
            assert(r.code == 403);
            free_resp(&r);
            expect(&c, "GET", dd, 0, 0, 404);
            snprintf(dd, sizeof dd, "/_DROP/%s/stolen3.txt", id);
            snprintf(dh, sizeof dh, "Destination: %s\r\n", dd);
            r = do_req(&c, "COPY", "/drop-src.txt", dh, 0, 0);
            assert(r.code == 403);
            free_resp(&r);
            expect(&c, "GET", dd, 0, 0, 404);
        }
        r = do_req(&c, "GET", "/drop-src.txt", 0, 0, 0);
        assert(r.code == 200 && !strcmp(r.body, "SHARED"));
        free_resp(&r);
        { // writes with a body: refused, the unread body closes the connection, nothing changes
            char raw[2048];
            const char *pp = "<?xml version=\"1.0\"?><D:propertyupdate xmlns:D=\"DAV:\"><D:set><D:prop><D:x>1</D:x></D:prop></D:set></D:propertyupdate>";
            int rn = snprintf(raw, sizeof raw, "PUT %s HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nPWNED", u1);
            assert(rn > 0 && rn < (int)sizeof raw);
            csend_try(&c, raw, (size_t)rn);
            assert(try_resp(&c, 0, &r) && r.code == 403);
            free_resp(&r);
            reconnect(&c, root);
            r = do_req(&c, "GET", u1, 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "STAGED"));
            free_resp(&r);
            rn = snprintf(raw, sizeof raw, "PROPPATCH %s HTTP/1.1\r\nHost: x\r\nContent-Length: %zu\r\n\r\n%s", u1, strlen(pp), pp);
            assert(rn > 0 && rn < (int)sizeof raw);
            csend_try(&c, raw, (size_t)rn);
            assert(try_resp(&c, 0, &r) && r.code == 403);
            free_resp(&r);
            reconnect(&c, root);
            char lk[512];
            snprintf(lk, sizeof lk, "%s/locknew.txt", db);
            const char *lb = "<D:lockinfo xmlns:D=\"DAV:\"/>";
            rn = snprintf(raw, sizeof raw, "LOCK %s HTTP/1.1\r\nHost: x\r\nContent-Length: %zu\r\n\r\n%s", lk, strlen(lb), lb);
            assert(rn > 0 && rn < (int)sizeof raw);
            csend_try(&c, raw, (size_t)rn);
            assert(try_resp(&c, 0, &r) && r.code == 403);
            free_resp(&r);
            reconnect(&c, root);
            expect(&c, "GET", lk, 0, 0, 404); // LOCK must not have created it
            r = do_req(&c, "GET", u1, 0, 0, 0);
            assert(r.code == 200 && !strcmp(r.body, "STAGED"));
            free_resp(&r);
        }
        expect(&c, "DELETE", "/drop-src.txt", 0, 0, 204);
        drop_done(id);
        expect(&c, "GET", u1, 0, 0, 404);
        r = do_req(&c, "OPTIONS", "/", 0, 0, 0);
        assert(r.code == 200);
        free_resp(&r);
    }
    { // named pipe in a shared folder must fail promptly instead of blocking a worker forever
        char fp[1024];
        snprintf(fp, sizeof fp, "%s/pipe.fifo", root);
        assert(!mkfifo(fp, 0600));
        const char *q = "GET /pipe.fifo HTTP/1.1\r\nHost: x\r\n\r\n";
        csend_try(&c, q, strlen(q));
        struct pollfd pf = {.fd = c.fd, .events = POLLIN};
        assert(poll(&pf, 1, 1000) == 1);
        Resp r;
        assert(try_resp(&c, 0, &r) && r.code == 403);
        free_resp(&r);
        unlink(fp);
    }

    close(c.fd);
    rm_rf(base);
    puts("WebDAV OPTIONS/PROPFIND/PUT/GET/Range/MOVE/COPY/DELETE/MKCOL/LOCK/PROPPATCH/escape/big100/unicode/drop passed");
    return 0;
}
