// SPDX-License-Identifier: GPL-3.0-only
// Force-included (gcc -include) so that src/dav.c, written for macOS, builds unchanged on Linux for tests.
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#define st_atimespec st_atim
#define st_mtimespec st_mtim
#define st_birthtimespec st_mtim // Linux stat has no creation time
#ifndef SO_NOSIGPIPE
#define SO_NOSIGPIPE SO_KEEPALIVE // harmless stand-in: the test programs ignore SIGPIPE instead
#endif
// Linux has no locked-file flags in stat, so nothing counts as locked.
#define UF_IMMUTABLE 0
#define UF_APPEND 0
#define SF_IMMUTABLE 0
#define SF_APPEND 0
#define st_flags st_nlink
// The path of an open file: fcntl(F_GETPATH) on a Mac, /proc here.
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#ifndef F_GETPATH
#define F_GETPATH 0x5f50
static inline int dav_getpath(int fd, char *path) {
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, PATH_MAX - 1);
    if (n < 0) return -1;
    path[n] = 0;
    return 0;
}
#define fcntl(fd, op, ...) \
    ((op) == F_GETPATH ? dav_getpath(fd, (char *)(intptr_t)(__VA_ARGS__ + 0)) : (fcntl)(fd, op, ##__VA_ARGS__))
#endif
