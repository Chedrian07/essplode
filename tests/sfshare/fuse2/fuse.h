// SPDX-License-Identifier: GPL-3.0-only
// The small part of the FUSE 2.9 interface that tools/haiku/sfshare.cpp uses, declared for machines that have the FUSE 2
// library but not its headers. It follows the library's binary layout on 64-bit Linux, so a program built with it can be
// linked to libfuse.so.2 and mounted. Fields sfshare leaves empty are untyped. For tests only: not for Haiku.
#pragma once
#include <stdint.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
#define FUSE_MAJOR_VERSION 2
#define FUSE_MINOR_VERSION 9

struct fuse_file_info {
    int flags;
    unsigned long fh_old;
    int writepage;
    unsigned int direct_io : 1, keep_cache : 1, flush : 1, nonseekable : 1, flock_release : 1, padding : 27;
    uint64_t fh, lock_owner;
};
typedef int (*fuse_fill_dir_t)(void *buf, const char *name, const struct stat *st, off_t off);
typedef void (*fuse_unused_op)(void);

struct fuse_operations {
    int (*getattr)(const char *, struct stat *);
    fuse_unused_op readlink, getdir, mknod;
    int (*mkdir)(const char *, mode_t);
    int (*unlink)(const char *);
    int (*rmdir)(const char *);
    fuse_unused_op symlink;
    int (*rename)(const char *, const char *);
    fuse_unused_op link;
    int (*chmod)(const char *, mode_t);
    int (*chown)(const char *, uid_t, gid_t);
    int (*truncate)(const char *, off_t);
    fuse_unused_op utime;
    int (*open)(const char *, struct fuse_file_info *);
    int (*read)(const char *, char *, size_t, off_t, struct fuse_file_info *);
    int (*write)(const char *, const char *, size_t, off_t, struct fuse_file_info *);
    int (*statfs)(const char *, struct statvfs *);
    int (*flush)(const char *, struct fuse_file_info *);
    int (*release)(const char *, struct fuse_file_info *);
    int (*fsync)(const char *, int, struct fuse_file_info *);
    fuse_unused_op setxattr, getxattr, listxattr, removexattr, opendir;
    int (*readdir)(const char *, void *, fuse_fill_dir_t, off_t, struct fuse_file_info *);
    fuse_unused_op releasedir, fsyncdir, init, destroy, access;
    int (*create)(const char *, mode_t, struct fuse_file_info *);
    int (*ftruncate)(const char *, off_t, struct fuse_file_info *);
    fuse_unused_op fgetattr, lock;
    int (*utimens)(const char *, const struct timespec[2]);
    fuse_unused_op bmap;
    unsigned int flags;
    fuse_unused_op ioctl, poll, write_buf, read_buf, flock, fallocate;
};
int fuse_main_real(int argc, char *argv[], const struct fuse_operations *op, size_t op_size, void *user_data);
#define fuse_main(argc, argv, op, user_data) fuse_main_real(argc, argv, op, sizeof(*(op)), user_data)
#ifdef __cplusplus
}
#endif
