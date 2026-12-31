// SPDX-License-Identifier: GPL-3.0-only
// The parts of Haiku's file system interface that tools/haiku/sfshare_haiku.cpp uses, so that check_haiku.cpp can run it
// elsewhere. Only for the tests; Haiku has its own.
#pragma once
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
typedef int32_t int32;
typedef uint32_t uint32;
typedef int32 status_t;
struct dirent;
struct fs_info;
struct module_info { const char *name; uint32 flags; status_t (*std_ops)(int32, ...); };
#define B_BUFFER_OVERFLOW ((status_t)-2147483000) // any value that is no errno
#define B_MODULE_INIT 1
#define B_MODULE_UNINIT 2
#define B_CURRENT_FS_API_VERSION "/v1"
struct fs_volume_ops;
struct fs_vnode_ops;
struct fs_volume { dev_t id; void *private_volume; fs_volume_ops *ops; };
struct fs_vnode { void *private_node; fs_vnode_ops *ops; };
struct fs_volume_ops {
    status_t (*unmount)(fs_volume *);
    status_t (*read_fs_info)(fs_volume *, struct fs_info *);
    status_t (*sync)(fs_volume *);
    status_t (*get_vnode)(fs_volume *, ino_t, fs_vnode *, int *, uint32 *, bool);
};
struct fs_vnode_ops {
    status_t (*lookup)(fs_volume *, fs_vnode *, const char *, ino_t *);
    status_t (*get_vnode_name)(fs_volume *, fs_vnode *, char *, size_t);
    status_t (*put_vnode)(fs_volume *, fs_vnode *, bool);
    status_t (*remove_vnode)(fs_volume *, fs_vnode *, bool);
    status_t (*set_flags)(fs_volume *, fs_vnode *, void *, int);
    status_t (*fsync)(fs_volume *, fs_vnode *, bool);
    status_t (*unlink)(fs_volume *, fs_vnode *, const char *);
    status_t (*rename)(fs_volume *, fs_vnode *, const char *, fs_vnode *, const char *);
    status_t (*access)(fs_volume *, fs_vnode *, int);
    status_t (*read_stat)(fs_volume *, fs_vnode *, struct stat *);
    status_t (*write_stat)(fs_volume *, fs_vnode *, const struct stat *, uint32);
    status_t (*create)(fs_volume *, fs_vnode *, const char *, int, int, void **, ino_t *);
    status_t (*open)(fs_volume *, fs_vnode *, int, void **);
    status_t (*close)(fs_volume *, fs_vnode *, void *);
    status_t (*free_cookie)(fs_volume *, fs_vnode *, void *);
    status_t (*read)(fs_volume *, fs_vnode *, void *, off_t, void *, size_t *);
    status_t (*write)(fs_volume *, fs_vnode *, void *, off_t, const void *, size_t *);
    status_t (*create_dir)(fs_volume *, fs_vnode *, const char *, int);
    status_t (*remove_dir)(fs_volume *, fs_vnode *, const char *);
    status_t (*open_dir)(fs_volume *, fs_vnode *, void **);
    status_t (*close_dir)(fs_volume *, fs_vnode *, void *);
    status_t (*free_dir_cookie)(fs_volume *, fs_vnode *, void *);
    status_t (*read_dir)(fs_volume *, fs_vnode *, void *, struct dirent *, size_t, uint32 *);
    status_t (*rewind_dir)(fs_volume *, fs_vnode *, void *);
};
struct file_system_module_info {
    module_info info;
    const char *short_name, *pretty_name;
    status_t (*mount)(fs_volume *, const char *, uint32, const char *, ino_t *);
};
extern "C" {
status_t publish_vnode(fs_volume *, ino_t, void *, fs_vnode_ops *, int, uint32);
status_t get_vnode(fs_volume *, ino_t, void **);
status_t put_vnode(fs_volume *, ino_t);
status_t remove_vnode(fs_volume *, ino_t);
status_t notify_entry_created(dev_t, ino_t, const char *, ino_t);
status_t notify_entry_removed(dev_t, ino_t, const char *, ino_t);
status_t notify_entry_moved(dev_t, ino_t, const char *, ino_t, const char *, ino_t);
status_t notify_stat_changed(dev_t, ino_t, ino_t, uint32);
}
