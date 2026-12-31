// SPDX-License-Identifier: GPL-3.0-only
#include "../src/suspend.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char name[64]; size_t total; } Prefix;

typedef struct {
    Prefix *p;
    size_t np;
    int bad;
} Info;

static void prefix_add(Info *in, const char *tag, size_t len) {
    char name[64];
    const char *dot = strchr(tag, '.');
    size_t n = dot ? (size_t)(dot - tag) : strlen(tag);
    if (n >= sizeof name) n = sizeof name - 1;
    memcpy(name, tag, n);
    name[n] = 0;
    for (size_t i = 0; i < in->np; i++)
        if (!strcmp(in->p[i].name, name)) {
            in->p[i].total += len;
            return;
        }
    Prefix *q = realloc(in->p, (in->np + 1) * sizeof *q);
    if (!q) { in->bad = 1; return; }
    in->p = q;
    snprintf(in->p[in->np].name, sizeof in->p[in->np].name, "%s", name);
    in->p[in->np].total = len;
    in->np++;
}

static void each(const char *tag, size_t len, void *arg) {
    Info *in = arg;
    printf("record %s %zu\n", tag, len);
    prefix_add(in, tag, len);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: snapinfo FILE\n");
        return 2;
    }
    Snap *s = snap_open(argv[1]);
    if (!s) {
        fprintf(stderr, "snapinfo: cannot open %s\n", argv[1]);
        return 1;
    }
    Info in = {0};
    snap_list(s, each, &in);
    if (in.bad) {
        free(in.p);
        snap_close(s);
        return 1;
    }
    for (size_t i = 0; i < in.np; i++)
        printf("total %s %zu\n", in.p[i].name, in.p[i].total);
    Machine m;
    if (snap_size(s, "machine") == sizeof m && snap_get(s, "machine", &m, sizeof m)) {
        char disk[PATH_MAX + 1];
        memcpy(disk, m.disk, PATH_MAX);
        disk[PATH_MAX] = 0;
        printf("machine version %u ram %llu low %llu high %llu cores %u disk %s\n",
            m.version, (unsigned long long)(m.low + m.high), (unsigned long long)m.low,
            (unsigned long long)m.high, m.cores, disk[0] ? disk : "-");
    } else
        printf("machine none\n");
    free(in.p);
    return snap_close(s) ? 1 : 0;
}
