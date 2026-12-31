// SPDX-License-Identifier: GPL-3.0-only
// sfshare for Linux: the Mac folders shared with this machine, as a FUSE 2 file system. Mostly for testing the client with
// ordinary programs; Haiku uses sfshare_haiku.cpp. See SHARE.md. The work is done in sfshare_dav.h; this file translates
// between it and the FUSE 2 high-level interface.
#ifndef FUSE_USE_VERSION
#define FUSE_USE_VERSION 26
#endif
#include "sfshare_dav.h"

#include <fuse.h>
#include <signal.h>
#include <sys/statvfs.h>

#if defined(FUSE_MAJOR_VERSION) && FUSE_MAJOR_VERSION >= 3
#error "sfshare needs the FUSE 2 interface"
#endif

using sf::fail;
static sf::Share *share;

static sf::Handle *handle(struct fuse_file_info *fi) { return (sf::Handle *)(uintptr_t)fi->fh; }

static void fill_stat(const sf::Attr &a, struct stat *st) {
    memset(st, 0, sizeof *st);
    st->st_mode = a.dir ? S_IFDIR | 0755 : S_IFREG | 0644;
    if (a.readonly) st->st_mode &= ~(mode_t)0222;
    st->st_nlink = a.dir ? 2 : 1;
    st->st_uid = geteuid(), st->st_gid = getegid();
    st->st_size = a.dir ? 0 : (off_t)a.size;
    st->st_blocks = (st->st_size + 511) / 512;
    st->st_blksize = 65536;
    st->st_atime = st->st_mtime = a.mtime, st->st_ctime = a.ctime;
}

// Nothing may escape into the C code of the FUSE library, not even running out of memory.
template <class F> static auto guarded(F f) -> decltype(f()) {
    try { return f(); }
    catch (const std::bad_alloc &) { return fail(ENOMEM); }
    catch (...) { return fail(EIO); }
}

static int fs_getattr(const char *path, struct stat *st) {
    return guarded([&] {
        sf::Attr a;
        int r = share->getattr(path, a);
        if (!r) fill_stat(a, st);
        return r;
    });
}
static int fs_readdir(const char *path, void *buf, fuse_fill_dir_t fill, off_t, struct fuse_file_info *) {
    return guarded([&] {
        sf::Listing kids;
        int r = share->list(path, kids);
        if (r) return r;
        fill(buf, ".", nullptr, 0), fill(buf, "..", nullptr, 0);
        for (auto &k : kids) {
            struct stat st;
            fill_stat(k.second, &st);
            if (fill(buf, k.first.c_str(), &st, 0)) return fail(ENOMEM); // never a short listing that looks complete
        }
        return 0;
    });
}
static int fs_open(const char *path, struct fuse_file_info *fi) {
    return guarded([&] {
        sf::Handle *h = nullptr;
        int r = share->open(path, fi->flags, h);
        if (!r) fi->fh = (uintptr_t)h;
        return r;
    });
}
static int fs_create(const char *path, mode_t, struct fuse_file_info *fi) {
    return guarded([&] {
        sf::Handle *h = nullptr;
        int r = share->create(path, fi->flags, h);
        if (!r) fi->fh = (uintptr_t)h;
        return r;
    });
}
static int fs_read(const char *, char *buf, size_t n, off_t off, struct fuse_file_info *fi) {
    return guarded([&] { return (int)share->read(*handle(fi), buf, n, off); });
}
static int fs_write(const char *, const char *buf, size_t n, off_t off, struct fuse_file_info *fi) {
    return guarded([&] { return (int)share->write(*handle(fi), buf, n, off); });
}
static int fs_flush(const char *, struct fuse_file_info *fi) {
    return guarded([&] { return share->flush(*handle(fi)); });
}
static int fs_fsync(const char *, int, struct fuse_file_info *fi) {
    return guarded([&] { return share->flush(*handle(fi)); });
}
static int fs_release(const char *, struct fuse_file_info *fi) {
    return guarded([&] { share->release(handle(fi)); return 0; });
}
static int fs_truncate(const char *path, off_t size) {
    return guarded([&] { return share->truncate(path, size); });
}
static int fs_ftruncate(const char *, off_t size, struct fuse_file_info *fi) {
    return guarded([&] { return share->truncate(*handle(fi), size); });
}
static int fs_mkdir(const char *path, mode_t) {
    return guarded([&] { return share->mkdir(path); });
}
static int fs_unlink(const char *path) {
    return guarded([&] { return share->unlink(path); });
}
static int fs_rmdir(const char *path) {
    return guarded([&] { return share->rmdir(path); });
}
static int fs_rename(const char *from, const char *to) {
    return guarded([&] { return share->rename(from, to); });
}

// The server cannot store permissions, owners or times. Say so, except when what is asked for is already the case.
// EPERM for the first two, as on FAT: chmod(1) keeps quiet about EOPNOTSUPP.
static int fs_chmod(const char *path, mode_t mode) {
    struct stat st;
    int r = fs_getattr(path, &st);
    return r ? r : (mode & 0777) == (st.st_mode & 0777) ? 0 : fail(EPERM);
}
static int fs_chown(const char *, uid_t uid, gid_t gid) {
    return (uid == (uid_t)-1 || uid == geteuid()) && (gid == (gid_t)-1 || gid == getegid()) ? 0 : fail(EPERM);
}
static int fs_utimens(const char *path, const struct timespec t[2]) {
    struct stat st;
    int r = fs_getattr(path, &st);
    if (r) return r;
    long long want = t ? (long long)t[1].tv_sec : (long long)time(nullptr), have = (long long)st.st_mtime;
#ifdef UTIME_NOW
    if (t && t[1].tv_nsec == UTIME_NOW) want = time(nullptr);
    if (t && t[1].tv_nsec == UTIME_OMIT) return 0;
#endif
    return want - have <= 2 && have - want <= 2 ? 0 : fail(EOPNOTSUPP); // "touch new-file" works
}
// The server does not tell how much room the Mac has. File managers refuse to copy to a full disk, so claim plenty;
// a disk that really is full is reported by the write.
static int fs_statfs(const char *, struct statvfs *s) {
    memset(s, 0, sizeof *s);
    s->f_bsize = s->f_frsize = 4096;
    s->f_blocks = s->f_bfree = s->f_bavail = 1ULL << 28; // 1 TiB
    s->f_files = s->f_ffree = 1u << 30;
    s->f_namemax = 255;
    return 0;
}

static int usage() {
    fputs("usage: sfshare [http://ADDRESS[:PORT]/] [--staging=FOLDER] [FUSE options] MOUNTPOINT\n"
          "       sfshare --check [http://ADDRESS[:PORT]/]\n"
          "The address is that of the emulator, http://10.0.2.2/, unless given.\n", stderr);
    return 2;
}

int main(int argc, char **argv) {
    static sf::Options o;
    std::vector<char *> rest = {argv[0]};
    bool check = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (!a.compare(0, 7, "http://")) {
            if (!sf::parse_address(a, o)) return usage();
        } else if (!a.compare(0, 10, "--staging=")) o.staging = a.substr(10);
        else if (a == "--check") check = true;
        else if (a == "-h" || a == "--help") return usage();
        else rest.push_back(argv[i]);
    }
    signal(SIGPIPE, SIG_IGN);
    if (o.staging.empty() && (o.staging = sf::default_staging()).empty()) {
        fputs("sfshare: no home folder; use --staging=FOLDER\n", stderr);
        return 1;
    }
    if (o.staging[0] != '/' || !sf::make_staging(o.staging)) {
        fprintf(stderr, "sfshare: cannot use %s for temporary files (it must be a full path to a folder, not a link, that only you "
                        "can write to; the same goes for \"unsaved\" in it)\n", o.staging.c_str());
        return 1;
    }
    share = new sf::Share(o); // lives as long as the process
    sf::Listing top;
    int r = share->list("/", top);
    if (r) {
        fprintf(stderr, "sfshare: no answer from the shared folders at http://%s:%d/: %s\n", o.host.c_str(), o.port, sf::error_text(r));
        return 1;
    }
    if (check) {
        for (auto &k : top) printf("%s%s\n", k.first.c_str(), k.second.dir ? "/" : "");
        return 0;
    }

    static struct fuse_operations ops; // assigned by name: the order of the fields differs between versions
    ops.getattr = fs_getattr, ops.readdir = fs_readdir, ops.open = fs_open, ops.create = fs_create;
    ops.read = fs_read, ops.write = fs_write, ops.flush = fs_flush, ops.fsync = fs_fsync, ops.release = fs_release;
    ops.truncate = fs_truncate, ops.ftruncate = fs_ftruncate, ops.mkdir = fs_mkdir, ops.unlink = fs_unlink;
    ops.rmdir = fs_rmdir, ops.rename = fs_rename, ops.chmod = fs_chmod, ops.chown = fs_chown;
    ops.utimens = fs_utimens, ops.statfs = fs_statfs;
    rest.push_back(nullptr);
    return fuse_main((int)rest.size() - 1, rest.data(), &ops, nullptr);
}
