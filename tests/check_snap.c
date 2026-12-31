// SPDX-License-Identifier: GPL-3.0-only
#include "../src/suspend.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static void wraw(FILE *f, const void *p, size_t n) { assert(fwrite(p, 1, n, f) == n); }
static void wu64(FILE *f, uint64_t v) { wraw(f, &v, 8); }
static void wrec(FILE *f, const char *tag, const void *p, uint64_t n) { wraw(f, tag, strlen(tag) + 1), wu64(f, n), wraw(f, p, n); }
static FILE *fresh(const char *p) { FILE *f = fopen(p, "wb"); assert(f); wraw(f, "SFSNAP1\n", 8); return f; }
static void shut(FILE *f) { assert(!fclose(f)); }
static int listed;
static size_t listed_bytes;
static void count(const char *tag, size_t len, void *arg) {
    (void)arg;
    listed++;
    listed_bytes += len;
    if (!strcmp(tag, "ram")) assert(len == 100000);
}
int main(int argc, char **argv) {
    char p[] = "/tmp/check_snapXXXXXX";
    int fd = mkstemp(p);
    assert(fd >= 0);
    close(fd);
    struct { int a; double b; } x = {7, 2.5}, y = {0};
    Snap *s = snap_create(p);
    assert(s);
    SNAP_PUT(s, "dev.x", x);
    char big[100000];
    memset(big, 0x5a, sizeof big);
    snap_put(s, "ram", big, sizeof big);
    Machine m = {.version = 1, .low = 2ull << 30, .high = 1ull << 30, .cores = 4, .disk = "/tmp/disk.img"};
    SNAP_PUT(s, "machine", m);
    assert(!snap_close(s));
    s = snap_open(p);
    assert(s && SNAP_GET(s, "dev.x", y) && y.a == 7 && y.b == 2.5);
    snap_list(s, count, NULL);
    assert(listed == 3 && listed_bytes == sizeof x + sizeof big + sizeof m);
    Machine mm;
    assert(SNAP_GET(s, "machine", mm) && mm.cores == 4 && !strcmp(mm.disk, "/tmp/disk.img"));
    int small;
    assert(!SNAP_GET(s, "dev.x", small) && !SNAP_GET(s, "absent", small));
    char part[10];
    assert(snap_size(s, "ram") == sizeof big && snap_read(s, "ram", 99990, part, 10) && part[9] == 0x5a && !snap_read(s, "ram", 99995, part, 10));
    snap_close(s);
    if (argc > 1) {
        FILE *a = fopen(p, "rb"), *b = fopen(argv[1], "wb");
        assert(a && b);
        char buf[65536];
        for (size_t n; (n = fread(buf, 1, sizeof buf, a));)
            assert(fwrite(buf, 1, n, b) == n);
        fclose(a);
        assert(!fclose(b));
    }
    FILE *f = fopen(p, "r+b");
    fseek(f, -50000, SEEK_END), ftruncate(fileno(f), ftell(f)), fclose(f);
    assert(!snap_open(p)); // a cut file is refused whole
    int v = 42, got = 0;
    uint64_t len = sizeof v;
    const char *bad_magic[] = {"", "SFS", "SFSNAP1", "SFSNAP2\n", "XXXXXXXX"};
    for (size_t i = 0; i < sizeof bad_magic / sizeof *bad_magic; i++) {
        f = fopen(p, "wb");
        assert(f);
        wraw(f, bad_magic[i], strlen(bad_magic[i])), shut(f);
        assert(!snap_open(p)); // wrong or truncated magic
    }
    f = fresh(p), shut(f); // zero records: an empty but valid file
    s = snap_open(p);
    assert(s && !SNAP_GET(s, "dev.x", got) && !snap_size(s, "dev.x") && !snap_read(s, "dev.x", 0, &got, sizeof got));
    snap_close(s);
    char a64[64];
    memset(a64, 'A', sizeof a64);
    f = fresh(p);
    wraw(f, a64, sizeof a64), wu64(f, sizeof v), wraw(f, &v, sizeof v), shut(f);
    assert(!snap_open(p)); // tag with no NUL in its first 64 bytes
    f = fresh(p);
    wrec(f, "ok", &v, sizeof v), wraw(f, "abc", 3), shut(f);
    assert(!snap_open(p)); // trailing tag with no NUL, refused whole
    f = fresh(p);
    wraw(f, "abc", 3), shut(f);
    assert(!snap_open(p)); // tag with no NUL at end of file
    f = fresh(p);
    wraw(f, "dev.x", 6), wu64(f, sizeof v + 1), wraw(f, &v, sizeof v), shut(f);
    assert(!snap_open(p)); // length one past the end
    f = fresh(p);
    wraw(f, "dev.x", 6), wu64(f, UINT64_MAX), wraw(f, &v, sizeof v), shut(f);
    assert(!snap_open(p)); // length past the end, no overflow into acceptance
    f = fresh(p);
    wraw(f, "dev.x", 6), wraw(f, &len, 3), shut(f);
    assert(!snap_open(p)); // truncated length field
    char tag64[65];
    memset(tag64, 'A', 64), tag64[64] = 0;
    f = fresh(p);
    wraw(f, tag64, sizeof tag64), wu64(f, sizeof v), wraw(f, &v, sizeof v), shut(f);
    assert(!snap_open(p)); // a 64-byte tag: 63 is the most that fits with its NUL
    char tag63[64];
    memset(tag63, 'B', 63), tag63[63] = 0;
    f = fresh(p);
    wrec(f, tag63, &v, sizeof v), shut(f);
    s = snap_open(p);
    assert(s && SNAP_GET(s, tag63, got) && got == v);
    snap_close(s);
    int first = 111, second[2] = {222, 333}, after = 77;
    long long wide = 0;
    char bytes[8];
    f = fresh(p);
    wrec(f, "dup", &first, sizeof first), wrec(f, "dup", second, sizeof second), wrec(f, "after", &after, sizeof after), shut(f);
    s = snap_open(p);
    assert(s && snap_size(s, "dup") == sizeof first && SNAP_GET(s, "dup", got) && got == first && !SNAP_GET(s, "dup", wide));
    assert(snap_read(s, "dup", 0, bytes, sizeof first) && !memcmp(bytes, &first, sizeof first) && !snap_read(s, "dup", 0, bytes, sizeof second));
    assert(SNAP_GET(s, "after", got) && got == after);
    snap_close(s); // duplicate tags: the first wins
    f = fresh(p);
    for (int i = 0; i < 10000; i++) {
        char tag[32];
        int val = i;
        snprintf(tag, sizeof tag, "r%d", i);
        wrec(f, tag, &val, sizeof val);
    }
    shut(f);
    s = snap_open(p);
    assert(s);
    for (int i = 0; i < 10000; i++) {
        char tag[32];
        int val = -1;
        snprintf(tag, sizeof tag, "r%d", i);
        assert(SNAP_GET(s, tag, val) && val == i);
    }
    assert(snap_size(s, "r0") == sizeof v && snap_size(s, "r9999") == sizeof v && !snap_size(s, "r10000"));
    snap_close(s);
    unlink(p);
    assert(!mkfifo(p, 0600));
    assert(!snap_open(p)); // no blocking read on a FIFO
    unlink(p);
    puts("SNAP OK");
    return 0;
}
