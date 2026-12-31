// SPDX-License-Identifier: GPL-3.0-only
// sfshare for Haiku: the Mac folders shared with this machine, through Haiku's own file system interface (userlandfs runs it
// in a normal process). See SHARE.md. The work is done in sfshare_dav.h; this file translates.
//
// Not through userlandfs's FUSE layer, which is broken in R1/beta6 and later: it can leave a folder locked for good.
//
// Haiku knows files by number, the Mac by name. The Tree below ties the two together. Rules:
//   - Haiku's functions (get_vnode, put_vnode, remove_vnode, notify_...) may call back into this file or wait for another
//     call to finish, so Tree::mu is never held around them, nor across network traffic.
//   - An Entry stays while Haiku knows its number (live), while it is in use here (pins), or while it has entries below it.
//   - A name that is being renamed or deleted is `moving`; whoever opens a file by its path checks afterwards that it was
//     still the same file.
//   - Folders on the way to a name must not move meanwhile: renaming a folder takes `folders` exclusively.
//   - Haiku hears about names in the order in which they changed: whoever changes the names in a folder holds `news` from
//     then until it has told Haiku. Unlike get_vnode and the like, notify_entry_... only queue a message, so `news`,
//     `folders` and `moving` may be held around them.
// Changes made on the Mac are found by listing the folders that a window may be showing again and again: see Watcher.
#include "sfshare_dav.h"

#include <list>
#include <thread>
#include <fs_info.h>
#include <fs_interface.h>
#include <dirent.h>
#include <NodeMonitor.h>
#include <pwd.h>
#include <shared_mutex>
#include <signal.h>
#include <syslog.h>

using sf::fail;
using std::string;
typedef std::unique_lock<std::mutex> Lock;
typedef std::shared_lock<std::shared_mutex> Shared;

static const ino_t ROOT = 1;

struct Cookie { sf::Handle *h; bool writes; }; // of an open file; h is null for a folder opened as a file

struct Entry {
    const ino_t id;
    const bool dir;
    string name;
    Entry *parent = nullptr; // null for the root, and for one that is deleted
    std::map<string, Entry *> kids;
    std::vector<Cookie *> open;
    unsigned version = 0; // changes whenever the name starts or stops meaning this file
    int pins = 0;
    bool live = false, moving = false;
    bool watched = false; // a folder with a Watch: the numbers in it stay, because windows go by them
    bool shown = false; // a folder that was also opened as a file. Tracker does that to a folder it shows, `ls` does not
    int busy = 0;           // operations here that are changing the names in this folder
    unsigned changes = 0;   // how many of those there were
    Entry(ino_t id, bool dir) : id(id), dir(dir) {}
};

struct Tree {
    std::mutex mu; // everything here and in the entries
    std::condition_variable moved;
    std::unordered_map<ino_t, Entry *> all;
    Entry *root;
    ino_t next = ROOT;
    size_t limit = 20000;

    Tree() { root = make(true); }
    ~Tree() { for (auto &e : all) delete e.second; }

    Entry *make(bool dir) {
        std::unique_ptr<Entry> e(new Entry(next, dir));
        all[next] = e.get();
        next++;
        return e.release();
    }
    bool path(const Entry *e, string &out) const {
        out.clear();
        for (; e != root; e = e->parent) {
            if (!e->parent) return false;
            out.insert(0, "/" + e->name);
        }
        if (out.empty()) out = "/";
        return true;
    }
    bool linked(const Entry *e) const {
        while (e != root && e->parent) e = e->parent;
        return e == root;
    }
    bool forget(Entry *e) { // unless something needs it
        if (e == root || e->live || e->pins || !e->kids.empty() || (e->parent && e->parent->watched)) return false;
        if (e->parent) e->parent->kids.erase(e->name);
        all.erase(e->id);
        delete e;
        return true;
    }
    // Haiku or somebody here let go of e. One that still has a name keeps its number for now.
    void let_go(Entry *e) {
        if (linked(e)) return;
        for (Entry *up; e; e = up) {
            up = e->parent;
            if (!forget(e)) return;
        }
    }
    // The name no longer means e.
    void detach(Entry *e) {
        if (e->parent) e->parent->kids.erase(e->name);
        e->parent = nullptr, e->version++;
        prune(e);
    }
    void prune(Entry *e) {
        std::vector<Entry *> kids;
        for (auto &k : e->kids) kids.push_back(k.second);
        for (Entry *k : kids) prune(k);
        forget(e);
    }
    Entry *find(Entry *dir, const string &name) {
        auto k = dir->kids.find(name);
        return k == dir->kids.end() ? nullptr : k->second;
    }
    Entry *add(Entry *dir, const string &name, bool is_dir) {
        if (all.size() >= limit) {
            struct Keep { Entry *e; ~Keep() { e->pins--; } } keep{(dir->pins++, dir)};
            prune(root);
            limit = std::max<size_t>(20000, all.size() * 2);
        }
        Entry *e = make(is_dir);
        e->name = name, e->parent = dir;
        dir->kids[name] = e;
        return e;
    }
    // The entry for something that is there now.
    Entry *get(Entry *dir, const string &name, bool is_dir) {
        Entry *e = find(dir, name);
        if (e && e->dir != is_dir) detach(e), e = nullptr; // replaced on the Mac by something else
        return e ? e : add(dir, name, is_dir);
    }
    // The entry for something just made. `before` is the number the name had before that, if any.
    Entry *get_new(Entry *dir, const string &name, bool is_dir, ino_t before) {
        Entry *e = find(dir, name);
        if (e && e->id == before) detach(e);
        return get(dir, name, is_dir);
    }
};

// A folder that a window may be showing, and what Haiku was told is in it.
struct Seen { ino_t id = 0; bool dir = false; string etag; };
struct Watch {
    Entry *dir; // pinned
    std::map<string, Seen> names;
    string etag;                // of the folder, before it was listed: changes when a name comes or goes
    long long at = 0, cost = 0; // when it was listed, and how long that took
};

struct Volume {
    sf::Share share;
    Tree tree;
    std::shared_mutex folders; // before `news`; may be held across network traffic
    std::mutex news;           // before Tree::mu; see above
    std::list<Watch> watches;  // the one listed last comes first; guarded by Tree::mu
    std::condition_variable wake;
    bool stop = false;         // guarded by Tree::mu
    size_t most_names = 10000; // folders with more are not watched
    std::thread watcher;
    explicit Volume(const sf::Options &o) : share(o) {}

    // The rest needs Tree::mu.
    Watch *watch_of(const Entry *dir) {
        for (Watch &w : watches) if (w.dir == dir) return &w;
        return nullptr;
    }
    // Two programs may change the same name at once, and get to telling it in the other order. So for a watched folder it
    // is what was told that decides what still has to be, and the next listing puts right what is left.
    // `name` is e now. Returns the number that must be told gone first, or 0: `old` if the folder is not watched.
    ino_t saw(const Entry *dir, const string &name, const Entry *e, ino_t old, bool &known) {
        known = false;
        if (Watch *w = watch_of(dir)) {
            Seen &s = w->names[name];
            old = s.id, known = old == e->id;
            s = {e->id, e->dir, ""};
        }
        return old == e->id ? 0 : old;
    }
    // `name` is not number id any more. Returns whether that must be told: `here` if the folder is not watched.
    bool lost(const Entry *dir, const string &name, ino_t id, bool here) {
        Watch *w = watch_of(dir);
        if (!w) return here;
        auto n = w->names.find(name);
        if (n == w->names.end() || n->second.id != id) return false;
        w->names.erase(n);
        return true;
    }
    void unwatch(std::list<Watch>::iterator w) {
        Entry *e = w->dir;
        watches.erase(w);
        e->pins--, e->watched = false;
        if (tree.linked(e)) return;
        Entry *up = e->parent;
        tree.prune(e);
        if (up) tree.let_go(up);
    }
};

static Volume &of(fs_volume *v) { return *(Volume *)v->private_volume; }
static Entry *of(fs_vnode *n) { return (Entry *)n->private_node; }

// Keeps an entry from being forgotten.
struct Pin {
    Tree &t;
    Entry *e = nullptr;
    explicit Pin(Tree &t) : t(t) {}
    Pin(const Pin &) = delete;
    void set(Entry *n) { e = n; if (e) e->pins++; } // with t.mu held
    ~Pin() {
        if (!e) return;
        Lock l(t.mu);
        e->pins--;
        t.let_go(e);
    }
};

// While names in a folder are being changed from here, what the server says about it may be old already.
struct Busy {
    Tree &t;
    Entry *a, *b;
    Busy(Tree &t, Entry *a, Entry *b = nullptr) : t(t), a(a), b(b) {
        Lock l(t.mu);
        a->busy++;
        if (b) b->busy++;
    }
    ~Busy() {
        Lock l(t.mu);
        a->busy--, a->changes++;
        if (b) b->busy--, b->changes++;
    }
};

template <class F> static status_t guarded(F f) {
    try { return f(); }
    catch (const std::bad_alloc &) { return fail(ENOMEM); }
    catch (...) { return fail(EIO); }
}
static string join(const string &dir, const string &name) { return dir == "/" ? dir + name : dir + "/" + name; }
static bool dots(const char *name) { return !strcmp(name, ".") || !strcmp(name, ".."); }

static int path_of(Volume &v, Entry *e, string &path) {
    Lock l(v.tree.mu);
    return v.tree.path(e, path) ? 0 : fail(ENOENT);
}
// Looks a name up on the Mac and pins its entry.
static int resolve(Volume &v, Entry *dir, const string &name, Pin &pin) {
    string path;
    int r = path_of(v, dir, path);
    if (r) return r;
    sf::Attr a;
    if ((r = v.share.getattr(join(path, name), a))) return r;
    Lock l(v.tree.mu);
    if (!v.tree.path(dir, path)) return fail(ENOENT);
    pin.set(v.tree.get(dir, name, a.dir));
    return 0;
}

/* ---- files by number ---- */
static fs_vnode_ops *node_ops();

static status_t fs_get_vnode(fs_volume *vol, ino_t id, fs_vnode *node, int *type, uint32 *flags, bool) {
    Tree &t = of(vol).tree;
    Lock l(t.mu);
    auto e = t.all.find(id);
    if (e == t.all.end() || !t.linked(e->second)) return fail(ENOENT);
    e->second->live = true;
    node->private_node = e->second, node->ops = node_ops();
    *type = e->second->dir ? S_IFDIR : S_IFREG, *flags = 0;
    return 0;
}
static status_t fs_put_vnode(fs_volume *vol, fs_vnode *node, bool) {
    Tree &t = of(vol).tree;
    Entry *e = of(node);
    Lock l(t.mu);
    e->live = false;
    t.let_go(e);
    return 0;
}
static status_t fs_lookup(fs_volume *vol, fs_vnode *dir, const char *name, ino_t *id) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        Entry *d = of(dir);
        if (!d->dir) return fail(ENOTDIR);
        Pin pin(v.tree);
        if (dots(name)) {
            Lock l(v.tree.mu);
            if (!v.tree.linked(d)) return fail(ENOENT);
            pin.set(name[1] && d->parent ? d->parent : d);
        } else {
            Shared f(v.folders);
            int r = resolve(v, d, name, pin);
            if (r) return r;
        }
        *id = pin.e->id;
        return get_vnode(vol, *id, nullptr);
    });
}
static status_t fs_get_vnode_name(fs_volume *vol, fs_vnode *node, char *buf, size_t size) {
    Volume &v = of(vol);
    Lock l(v.tree.mu);
    Entry *e = of(node);
    if (e != v.tree.root && !e->parent) return fail(ENOENT);
    const char *name = e == v.tree.root ? "." : e->name.c_str();
    if (strlen(name) >= size) return fail(ENAMETOOLONG);
    strcpy(buf, name);
    return 0;
}

/* ---- stat ---- */
static std::vector<sf::NodeRef> open_nodes(Volume &v, Entry *e, bool writes) { // the newest first
    Lock l(v.tree.mu);
    std::vector<sf::NodeRef> out;
    for (size_t i = e->open.size(); i--;)
        if (e->open[i]->writes || !writes) out.push_back(e->open[i]->h->node);
    return out;
}
static int attr_of(Volume &v, Entry *e, sf::Attr &a) {
    string path;
    int r;
    {
        Shared f(v.folders);
        if (!(r = path_of(v, e, path))) return v.share.getattr(path, a);
    }
    std::vector<sf::NodeRef> open = open_nodes(v, e, false); // deleted, but still open
    if (open.empty()) return r;
    v.share.getattr(*open[0], a);
    return 0;
}
static status_t fs_read_stat(fs_volume *vol, fs_vnode *node, struct stat *st) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        Entry *e = of(node);
        sf::Attr a;
        int r = attr_of(v, e, a);
        if (r) return r;
        memset(st, 0, sizeof *st);
        st->st_dev = vol->id, st->st_ino = e->id;
        st->st_mode = e->dir ? S_IFDIR | 0755 : S_IFREG | 0644;
        if (a.readonly) st->st_mode &= ~(mode_t)0222;
        st->st_nlink = 1;
        st->st_uid = geteuid(), st->st_gid = getegid();
        st->st_size = e->dir ? 0 : (off_t)a.size;
        st->st_blocks = (st->st_size + 511) / 512;
        st->st_blksize = 65536;
        st->st_atime = st->st_mtime = a.mtime, st->st_ctime = a.ctime;
#ifdef __HAIKU__
        st->st_crtime = a.ctime;
#endif
        return 0;
    });
}
static status_t fs_access(fs_volume *vol, fs_vnode *node, int mode) {
    return guarded([&]() -> status_t {
        sf::Attr a;
        int r = attr_of(of(vol), of(node), a);
        return r ? r : (mode & W_OK) && a.readonly ? fail(EACCES) : (mode & X_OK) && !of(node)->dir ? fail(EACCES) : 0;
    });
}

// Opens e by its path, and makes sure that the path meant e all the time. Never truncates: it might be another file.
static int open_entry(Volume &v, Entry *e, int flags, sf::Handle *&h) {
    for (;;) {
        string path;
        unsigned version;
        {
            Shared f(v.folders);
            {
                Lock l(v.tree.mu);
                v.tree.moved.wait(l, [&] { return !e->moving; });
                if (!v.tree.path(e, path)) return fail(ENOENT);
                version = e->version;
            }
            int r = v.share.open(path, flags & ~O_TRUNC, h);
            Lock l(v.tree.mu);
            if (e->version == version && v.tree.linked(e)) return r;
        }
        if (h) v.share.release(h), h = nullptr;
    }
}
// Tracker listens for changes by folder, so the folder has to be named.
static void changed(fs_volume *vol, Entry *e) {
    ino_t dir;
    {
        Lock l(of(vol).tree.mu);
        if (!e->parent) return;
        dir = e->parent->id;
    }
    notify_stat_changed(vol->id, dir, e->id, B_STAT_SIZE | B_STAT_MODIFICATION_TIME);
}
static status_t fs_write_stat(fs_volume *vol, fs_vnode *node, const struct stat *st, uint32 mask) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        Entry *e = of(node);
        // The server cannot store permissions, owners or times. Say so, except when it is that way already.
        if (mask & (B_STAT_MODE | B_STAT_UID | B_STAT_GID | B_STAT_MODIFICATION_TIME)) {
            struct stat now;
            int r = fs_read_stat(vol, node, &now);
            if (r) return r;
            if ((mask & B_STAT_MODE) && (st->st_mode & 0777) != (now.st_mode & 0777)) return fail(EPERM);
            if ((mask & B_STAT_UID) && st->st_uid != now.st_uid) return fail(EPERM);
            if ((mask & B_STAT_GID) && st->st_gid != now.st_gid) return fail(EPERM);
            long long off = (long long)st->st_mtime - (long long)now.st_mtime;
            if ((mask & B_STAT_MODIFICATION_TIME) && !(mask & B_STAT_SIZE) && (off > 2 || off < -2)) return fail(EOPNOTSUPP);
        }
        if (!(mask & B_STAT_SIZE)) return 0;
        if (e->dir) return fail(EISDIR);
        if (st->st_size < 0) return fail(EINVAL);
        std::vector<sf::NodeRef> open = open_nodes(v, e, true);
        int r;
        if (!open.empty()) r = v.share.truncate(*open[0], st->st_size); // saved when it is closed
        else {
            sf::Handle *h = nullptr;
            if ((r = open_entry(v, e, O_WRONLY, h))) return r;
            r = v.share.truncate_now(*h, st->st_size);
            v.share.release(h);
        }
        if (!r) changed(vol, e);
        return r;
    });
}

/* ---- open files ---- */
static Cookie *enter(Volume &v, Entry *e, sf::Handle *h, int mode) { // takes h, also when it throws
    try {
        std::unique_ptr<Cookie> c(new Cookie{h, (mode & O_ACCMODE) != O_RDONLY});
        Lock l(v.tree.mu);
        if (h) e->open.push_back(c.get());
        return c.release();
    } catch (...) {
        if (h) v.share.release(h);
        throw;
    }
}
static void leave(Volume &v, Entry *e, Cookie *cookie) {
    std::unique_ptr<Cookie> c(cookie);
    if (!c->h) return;
    {
        Lock l(v.tree.mu);
        e->open.erase(std::find(e->open.begin(), e->open.end(), cookie));
    }
    v.share.release(c->h);
}
static int open_file(Volume &v, Entry *e, int mode, sf::Handle *&h) {
    int r = open_entry(v, e, mode, h);
    bool cut = (mode & O_TRUNC) && (mode & O_ACCMODE) != O_RDONLY;
    if (!r && cut && (r = v.share.truncate(*h, 0))) v.share.release(h), h = nullptr;
    return r;
}
static status_t fs_open(fs_volume *vol, fs_vnode *node, int mode, void **cookie) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        Entry *e = of(node);
        sf::Handle *h = nullptr;
        if (e->dir) { // Haiku opens folders this way too, to look at their attributes
            if ((mode & O_ACCMODE) != O_RDONLY) return fail(EISDIR);
            Lock l(v.tree.mu);
            e->shown = true;
        } else {
            int r = open_file(v, e, mode, h);
            if (r) return r;
        }
        *cookie = enter(v, e, h, mode);
        return 0;
    });
}
// Something new was made here. `before` is the number that the name had, if any: it was deleted on the Mac.
static void announce(fs_volume *vol, Entry *d, const char *name, bool dir, ino_t before, Pin &pin) {
    Volume &v = of(vol);
    Lock n(v.news);
    ino_t gone;
    bool known;
    {
        Lock l(v.tree.mu);
        Entry *old = v.tree.find(d, name);
        gone = old ? old->id : 0;
        pin.set(v.tree.get_new(d, name, dir, before));
        gone = v.saw(d, name, pin.e, gone, known);
    }
    if (gone) notify_entry_removed(vol->id, d->id, name, gone);
    if (!known) notify_entry_created(vol->id, d->id, name, pin.e->id);
}
static status_t create(fs_volume *vol, Entry *d, const char *name, int mode, void **cookie, ino_t *id) {
    Volume &v = of(vol);
    sf::Handle *h = nullptr;
    bool made;
    Pin pin(v.tree);
    Busy busy(v.tree, d);
    {
        Shared f(v.folders);
        string path;
        ino_t before;
        {
            Lock l(v.tree.mu);
            if (!v.tree.path(d, path)) return fail(ENOENT);
            Entry *old = v.tree.find(d, name);
            before = old ? old->id : 0;
        }
        int r = v.share.create(join(path, name), mode & ~O_TRUNC, h, &made);
        if (r) return r;
        if (made) {
            try { announce(vol, d, name, false, before, pin); }
            catch (...) { v.share.release(h); throw; }
        } else {
            Lock l(v.tree.mu);
            pin.set(v.tree.get(d, name, false));
        }
    }
    if (!made) { // somebody else made it: a rename may be giving the name to another file right now
        v.share.release(h), h = nullptr;
        int r = open_file(v, pin.e, mode, h);
        if (r) return r == fail(ENOENT) ? fail(EAGAIN) : r;
    }
    Cookie *c = enter(v, pin.e, h, mode);
    status_t r = get_vnode(vol, pin.e->id, nullptr); // the reference that Haiku expects from create()
    if (r) { leave(v, pin.e, c); return r; }
    *cookie = c, *id = pin.e->id;
    return 0;
}
static status_t fs_create(fs_volume *vol, fs_vnode *dir, const char *name, int mode, int, void **cookie, ino_t *id) {
    return guarded([&]() -> status_t {
        if (dots(name)) return fail(EINVAL);
        for (int tries = 0; tries < 10; tries++) {
            status_t r = create(vol, of(dir), name, mode, cookie, id);
            if (r != fail(EAGAIN)) return r;
        }
        return fail(ENOENT);
    });
}
static status_t fs_close(fs_volume *vol, fs_vnode *node, void *cookie) {
    return guarded([&]() -> status_t {
        Cookie *c = (Cookie *)cookie;
        if (!c->h) return 0;
        int r = of(vol).share.flush(*c->h);
        if (c->writes) changed(vol, of(node));
        return r;
    });
}
static status_t fs_free_cookie(fs_volume *vol, fs_vnode *node, void *cookie) {
    return guarded([&]() -> status_t {
        leave(of(vol), of(node), (Cookie *)cookie);
        return 0;
    });
}
static status_t fs_read(fs_volume *vol, fs_vnode *, void *cookie, off_t pos, void *buf, size_t *len) {
    return guarded([&]() -> status_t {
        Cookie *c = (Cookie *)cookie;
        size_t want = *len;
        *len = 0;
        if (!c->h) return fail(EISDIR);
        if (pos < 0) return fail(EINVAL);
        ssize_t r = of(vol).share.read(*c->h, (char *)buf, want, pos);
        if (r < 0) return (status_t)r;
        *len = (size_t)r;
        return 0;
    });
}
static status_t fs_write(fs_volume *vol, fs_vnode *, void *cookie, off_t pos, const void *buf, size_t *len) {
    return guarded([&]() -> status_t {
        Cookie *c = (Cookie *)cookie;
        size_t want = *len;
        *len = 0;
        if (!c->h) return fail(EISDIR);
        if (pos < 0) return fail(EINVAL);
        ssize_t r = of(vol).share.write(*c->h, (const char *)buf, want, pos);
        if (r < 0) return (status_t)r;
        *len = (size_t)r;
        return 0;
    });
}
static status_t fs_set_flags(fs_volume *, fs_vnode *, void *cookie, int flags) {
    Cookie *c = (Cookie *)cookie;
    if (c->h) c->h->append = (flags & O_APPEND) != 0;
    return 0;
}
static status_t fs_fsync(fs_volume *vol, fs_vnode *node, bool) {
    return guarded([&]() -> status_t {
        int bad = 0;
        for (auto &n : open_nodes(of(vol), of(node), true)) {
            int r = of(vol).share.flush(*n);
            if (r) bad = r;
        }
        return bad;
    });
}

/* ---- names ---- */
static status_t fs_mkdir(fs_volume *vol, fs_vnode *dir, const char *name, int) {
    return guarded([&]() -> status_t {
        if (dots(name)) return fail(EEXIST);
        Volume &v = of(vol);
        Entry *d = of(dir);
        Pin pin(v.tree);
        Busy busy(v.tree, d);
        {
            Shared f(v.folders);
            string path;
            ino_t before;
            {
                Lock l(v.tree.mu);
                if (!v.tree.path(d, path)) return fail(ENOENT);
                Entry *old = v.tree.find(d, name);
                before = old ? old->id : 0;
            }
            int r = v.share.mkdir(join(path, name));
            if (r) return r;
            announce(vol, d, name, true, before, pin);
        }
        return 0;
    });
}

// Tells Haiku that a file is deleted: it goes for good once nobody uses it any more. Haiku may call back for this, so no lock
// may be held. If it does not know the number any more there is nothing to tell: fs_get_vnode refuses detached entries.
static void bury(fs_volume *vol, ino_t id) {
    if (!id || get_vnode(vol, id, nullptr)) return;
    remove_vnode(vol, id);
    put_vnode(vol, id);
}
// Marks entries as moving, and waits for others doing the same to them.
struct Moving {
    Tree &t;
    Entry *a, *b;
    Moving(Tree &t, Entry *a, Entry *b) : t(t), a(a), b(b) {
        Lock l(t.mu);
        t.moved.wait(l, [&] { return !a->moving && !(b && b->moving); });
        a->moving = true, a->version++;
        if (b) b->moving = true, b->version++;
    }
    ~Moving() {
        {
            Lock l(t.mu);
            a->moving = false, a->version++;
            if (b) b->moving = false, b->version++;
        }
        t.moved.notify_all();
    }
};

static status_t remove(fs_volume *vol, fs_vnode *dir, const char *name, bool folder) {
    return guarded([&]() -> status_t {
        if (dots(name)) return fail(EINVAL);
        Volume &v = of(vol);
        Entry *d = of(dir);
        ino_t id;
        {
            Pin pin(v.tree);
            Busy busy(v.tree, d);
            Shared f(v.folders);
            int r = resolve(v, d, name, pin);
            if (r) return r;
            Entry *e = pin.e;
            id = e->id;
            Moving m(v.tree, e, nullptr);
            string path;
            {
                Lock l(v.tree.mu);
                if (e->parent != d || e->name != name || !v.tree.path(e, path)) return fail(ENOENT); // somebody was faster
            }
            if ((r = folder ? v.share.rmdir(path) : v.share.unlink(path))) return r;
            Lock n(v.news);
            bool tell;
            {
                Lock l(v.tree.mu);
                tell = v.lost(d, name, id, v.tree.find(d, name) == e);
                v.tree.detach(e);
            }
            if (tell) notify_entry_removed(vol->id, d->id, name, id);
        }
        bury(vol, id);
        return 0;
    });
}
static status_t fs_unlink(fs_volume *vol, fs_vnode *dir, const char *name) { return remove(vol, dir, name, false); }
static status_t fs_rmdir(fs_volume *vol, fs_vnode *dir, const char *name) { return remove(vol, dir, name, true); }

static status_t fs_rename(fs_volume *vol, fs_vnode *from_dir, const char *from, fs_vnode *to_dir, const char *to) {
    return guarded([&]() -> status_t {
        if (dots(from) || dots(to)) return fail(EINVAL);
        Volume &v = of(vol);
        Entry *fd = of(from_dir), *td = of(to_dir);
        if (fd == td && !strcmp(from, to)) return 0;
        ino_t id, gone = 0;
        {
            Pin src(v.tree), dst(v.tree);
            Busy busy(v.tree, fd, td);
            Shared shared(v.folders);
            int r = resolve(v, fd, from, src);
            if (r) return r;
            Entry *e = src.e;
            id = e->id;
            std::unique_lock<std::shared_mutex> alone(v.folders, std::defer_lock);
            if (e->dir) shared.unlock(), alone.lock();
            {
                Lock l(v.tree.mu);
                dst.set(v.tree.find(td, to));
            }
            Moving m(v.tree, e, dst.e);
            string a, b;
            {
                Lock l(v.tree.mu);
                if (e->parent != fd || e->name != from || !v.tree.path(e, a) || !v.tree.path(td, b)) return fail(ENOENT);
            }
            if ((r = v.share.rename(a, join(b, to)))) return r;
            Lock n(v.news);
            ino_t old;
            bool tell, known;
            {
                Lock l(v.tree.mu);
                if (Entry *old = v.tree.find(td, to)) gone = old->id, v.tree.detach(old); // also one that a lookup made just now
                bool here = v.tree.find(fd, from) == e;
                if (here) fd->kids.erase(from); // else that name was given to a new file already
                e->name = to, e->parent = td;
                td->kids[to] = e;
                tell = v.lost(fd, from, id, here), old = v.saw(td, to, e, gone, known);
            }
            if (old) notify_entry_removed(vol->id, td->id, to, old);
            if (tell) notify_entry_moved(vol->id, fd->id, from, td->id, to, id);
            else if (!known) notify_entry_created(vol->id, td->id, to, id);
        }
        bury(vol, gone);
        return 0;
    });
}

/* ---- folders ---- */
struct DirCookie {
    std::mutex mu;
    bool read = false;
    size_t at = 0; // 0 and 1 are "." and ".."
    sf::Listing kids;
};
static status_t fs_open_dir(fs_volume *, fs_vnode *node, void **cookie) {
    if (!of(node)->dir) return fail(ENOTDIR);
    return guarded([&]() -> status_t { *cookie = new DirCookie; return 0; });
}
static status_t fs_close_dir(fs_volume *, fs_vnode *, void *) { return 0; }
static status_t fs_free_dir_cookie(fs_volume *, fs_vnode *, void *cookie) { delete (DirCookie *)cookie; return 0; }
static status_t fs_rewind_dir(fs_volume *, fs_vnode *, void *cookie) {
    DirCookie *c = (DirCookie *)cookie;
    Lock l(c->mu);
    c->read = false, c->at = 0;
    return 0;
}
// Haiku has just read what is in d. If that is for a window, d is watched from now on.
static void watch(Volume &v, Entry *d, const sf::Listing &kids) {
    static const size_t MOST = 16; // Haiku does not say when a window is closed, so the ones listed last are kept
    Lock l(v.tree.mu);
    if (!d->shown || v.stop || !v.tree.linked(d) || kids.size() > v.most_names) return;
    for (auto w = v.watches.begin(); w != v.watches.end(); ++w)
        if (w->dir == d) { // what a window was told before is still what the Mac's changes are measured against
            v.watches.splice(v.watches.begin(), v.watches, w);
            return;
        }
    Watch w;
    w.dir = d;
    for (auto &k : kids) w.names[k.first] = {v.tree.get(d, k.first, k.second.dir)->id, k.second.dir, k.second.etag};
    v.watches.push_front(std::move(w));
    d->pins++, d->watched = true;
    if (v.watches.size() > MOST) v.unwatch(std::prev(v.watches.end()));
    v.wake.notify_all();
}

struct News { enum { CREATED, REMOVED, CHANGED } what; string name; ino_t id; };

// Lists a watched folder again and tells Haiku what is different. Fails if the Mac does not answer.
static int look_again(fs_volume *vol, Entry *d) { // d is pinned
    Volume &v = of(vol);
    sf::Listing kids;
    sf::Attr self;
    unsigned changes;
    int r;
    long long start = sf::now_ms(), age, cost;
    {
        Shared f(v.folders);
        string path, etag;
        {
            Lock l(v.tree.mu);
            Watch *w = v.watch_of(d);
            if (!w || d->busy) return 0;
            r = v.tree.path(d, path) ? 0 : fail(ENOENT);
            changes = d->changes, etag = w->etag, age = start - w->at, cost = w->cost;
        }
        // Big folders take long to list. One in which no name came or went is listed less often, for new sizes and times.
        if (!r && age < cost * 5) return 0;
        if (!r) r = v.share.getattr(path, self);
        if (!r && age < cost * 40 && self.etag == etag) return 0;
        start = sf::now_ms();
        if (!r) r = v.share.list(path, kids);
        cost = sf::now_ms() - start;
    }
    std::vector<News> news;
    std::vector<ino_t> dead;
    {
        Lock n(v.news);
        {
            Lock l(v.tree.mu);
            auto w = v.watches.begin();
            while (w != v.watches.end() && w->dir != d) ++w;
            if (w == v.watches.end()) return 0;
            if (r == fail(ENOENT) || r == fail(ENOTDIR)) { v.unwatch(w); return 0; } // deleted: the folder above tells that
            if (r) return r;
            if (d->busy || d->changes != changes || v.stop) return 0; // old by now: next time
            std::map<string, Seen> now;
            for (auto &k : kids) {
                Entry *e = v.tree.get(d, k.first, k.second.dir);
                auto was = w->names.find(k.first);
                bool known = was != w->names.end() && was->second.id == e->id;
                if (!known) news.push_back({News::CREATED, k.first, e->id});
                else if (was->second.etag != k.second.etag) news.push_back({News::CHANGED, k.first, e->id});
                now[k.first] = {e->id, k.second.dir, k.second.etag};
            }
            std::vector<News> gone; // told first: a name may have a new number
            for (auto &was : w->names) {
                auto k = now.find(was.first);
                if (k != now.end() && k->second.id == was.second.id) continue;
                gone.push_back({News::REMOVED, was.first, was.second.id});
                dead.push_back(was.second.id);
            }
            news.insert(news.begin(), gone.begin(), gone.end());
            for (News &x : gone) { // nothing below throws
                Entry *e = v.tree.find(d, x.name);
                if (e && e->id == x.id) v.tree.detach(e); // a new file of that name gets a new number
            }
            w->names.swap(now);
            w->etag = self.etag, w->at = start, w->cost = cost;
        }
        for (auto &x : news) {
            if (x.what == News::CREATED) notify_entry_created(vol->id, d->id, x.name.c_str(), x.id);
            else if (x.what == News::REMOVED) notify_entry_removed(vol->id, d->id, x.name.c_str(), x.id);
            else notify_stat_changed(vol->id, d->id, x.id, B_STAT_SIZE | B_STAT_MODIFICATION_TIME);
        }
    }
    for (ino_t id : dead) bury(vol, id);
    return 0;
}
// The thread that does it, as often as names may be reused.
static void keep_looking(fs_volume *vol) {
    Volume &v = of(vol);
    bool answers = true;
    for (;;) {
        std::vector<Entry *> dirs;
        {
            Lock l(v.tree.mu);
            v.wake.wait(l, [&] { return v.stop || !v.watches.empty(); });
            v.wake.wait_for(l, std::chrono::milliseconds(answers ? v.share.options().attr_ms : 30000), [&] { return v.stop; });
            if (v.stop) return;
        }
        answers = true;
        guarded([&]() -> status_t {
            {
                Lock l(v.tree.mu);
                for (Watch &w : v.watches) dirs.push_back(w.dir);
            }
            for (Entry *d : dirs) {
                Pin pin(v.tree);
                {
                    Lock l(v.tree.mu);
                    if (v.stop) break;
                    if (!v.watch_of(d)) continue; // it may not even exist any more
                    pin.set(d);
                }
                long long start = sf::now_ms();
                int r = guarded([&]() -> status_t { return look_again(vol, d); });
                if (r && sf::now_ms() - start > 3000) { answers = false; break; } // or every folder would wait for the Mac in turn
            }
            return 0;
        });
    }
}
static void stop_looking(Volume &v) {
    {
        Lock l(v.tree.mu);
        v.stop = true;
    }
    v.wake.notify_all();
    if (v.watcher.joinable()) v.watcher.join();
    Lock l(v.tree.mu);
    while (!v.watches.empty()) v.unwatch(v.watches.begin());
}
static status_t fs_read_dir(fs_volume *vol, fs_vnode *node, void *cookie, struct dirent *buf, size_t size, uint32 *num) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        Entry *d = of(node);
        DirCookie *c = (DirCookie *)cookie;
        uint32 most = *num, n = 0;
        *num = 0;
        Lock lc(c->mu);
        if (!c->read) {
            Shared f(v.folders);
            string path;
            int r = path_of(v, d, path);
            if (!r) r = v.share.list(path, c->kids);
            if (r) return r;
            c->read = true;
            watch(v, d, c->kids);
        }
        Lock l(v.tree.mu);
        if (!v.tree.linked(d)) return 0; // deleted: empty
        char *p = (char *)buf;
        while (n < most && c->at < c->kids.size() + 2) {
            const string name = c->at == 0 ? "." : c->at == 1 ? ".." : c->kids[c->at - 2].first;
            size_t need = (offsetof(struct dirent, d_name) + name.size() + 1 + 7) & ~(size_t)7;
            if (need > size) {
                if (!n) return B_BUFFER_OVERFLOW;
                break;
            }
            struct dirent *e = (struct dirent *)p;
            memset(p, 0, need);
            e->d_ino = c->at == 0 ? d->id : c->at == 1 ? (d->parent ? d->parent : d)->id
                                          : v.tree.get(d, name, c->kids[c->at - 2].second.dir)->id;
#ifdef __HAIKU__
            e->d_dev = e->d_pdev = vol->id, e->d_pino = d->id;
#endif
            e->d_reclen = (unsigned short)need;
            memcpy(p + offsetof(struct dirent, d_name), name.c_str(), name.size() + 1);
            p += need, size -= need, n++, c->at++;
        }
        *num = n;
        return 0;
    });
}

/* ---- the whole volume ---- */
static status_t fs_unmount(fs_volume *vol) {
    stop_looking(of(vol));
    // Gives back the reference from publish_vnode in fs_mount. Haiku leaves that to us: otherwise the top folder outlives the
    // unmount, and the next program to look into it (Tracker, closing a window) crashes the kernel.
    put_vnode(vol, ROOT);
    delete (Volume *)vol->private_volume;
    vol->private_volume = nullptr;
    return 0;
}
// The server does not tell how much room the Mac has. File managers refuse to copy to a full disk, so claim plenty;
// a disk that really is full is reported by the write.
static status_t fs_read_info(fs_volume *, struct fs_info *info) {
    info->flags = B_FS_IS_PERSISTENT | B_FS_IS_SHARED;
    info->block_size = 4096, info->io_size = 65536;
    info->total_blocks = info->free_blocks = 1LL << 28; // 1 TiB
    info->total_nodes = info->free_nodes = 1LL << 30;
    strcpy(info->device_name, "");
    strcpy(info->volume_name, "Mac");
    return 0;
}
static status_t fs_sync(fs_volume *vol) {
    return guarded([&]() -> status_t {
        Volume &v = of(vol);
        std::vector<sf::NodeRef> nodes;
        {
            Lock l(v.tree.mu);
            for (auto &e : v.tree.all)
                for (Cookie *c : e.second->open)
                    if (c->writes) nodes.push_back(c->h->node);
        }
        int bad = 0;
        for (auto &n : nodes) {
            int r = v.share.flush(*n);
            if (r) bad = r;
        }
        return bad;
    });
}

static fs_vnode_ops *node_ops() { // assigned by name; what is missing here is not supported
    static fs_vnode_ops ops = [] {
        fs_vnode_ops o;
        memset(&o, 0, sizeof o);
        o.lookup = fs_lookup, o.get_vnode_name = fs_get_vnode_name, o.put_vnode = fs_put_vnode, o.remove_vnode = fs_put_vnode;
        o.set_flags = fs_set_flags, o.fsync = fs_fsync, o.unlink = fs_unlink, o.rename = fs_rename, o.access = fs_access;
        o.read_stat = fs_read_stat, o.write_stat = fs_write_stat, o.create = fs_create, o.open = fs_open;
        o.close = fs_close, o.free_cookie = fs_free_cookie, o.read = fs_read, o.write = fs_write;
        o.create_dir = fs_mkdir, o.remove_dir = fs_rmdir, o.open_dir = fs_open_dir, o.close_dir = fs_close_dir;
        o.free_dir_cookie = fs_free_dir_cookie, o.read_dir = fs_read_dir, o.rewind_dir = fs_rewind_dir;
        return o;
    }();
    return &ops;
}
static fs_volume_ops *volume_ops() {
    static fs_volume_ops ops = [] {
        fs_volume_ops o;
        memset(&o, 0, sizeof o);
        o.unmount = fs_unmount, o.read_fs_info = fs_read_info, o.sync = fs_sync, o.get_vnode = fs_get_vnode;
        return o;
    }();
    return &ops;
}

// args: [http://ADDRESS[:PORT]/] [--staging=FOLDER]
static status_t fs_mount(fs_volume *vol, const char *, uint32, const char *args, ino_t *root) {
    return guarded([&]() -> status_t {
        sf::Options o;
        string all = args ? args : "";
        for (size_t at = 0; at < all.size();) {
            size_t end = std::min(all.find(' ', at), all.size());
            string word = all.substr(at, end - at);
            at = end + 1;
            if (word.empty()) continue;
            if (!word.compare(0, 10, "--staging=")) o.staging = word.substr(10);
            else if (!sf::parse_address(word, o)) {
                syslog(LOG_ERR, "sfshare: cannot understand \"%s\"", word.c_str());
                return fail(EINVAL);
            }
        }
        signal(SIGPIPE, SIG_IGN);
        if (o.staging.empty()) o.staging = sf::default_staging();
        if (o.staging.empty() || o.staging[0] != '/' || !sf::make_staging(o.staging)) {
            syslog(LOG_ERR, "sfshare: cannot use \"%s\" for temporary files (it must be a full path to a folder, not a link, that "
                            "only you can write to; the same goes for \"unsaved\" in it)", o.staging.c_str());
            return fail(EACCES);
        }
        std::unique_ptr<Volume> v(new Volume(o));
        sf::Attr top;
        int r = v->share.getattr("/", top);
        if (r) {
            syslog(LOG_ERR, "sfshare: no answer from the shared folders at http://%s:%d/: %s", o.host.c_str(), o.port, sf::error_text(r));
            return r;
        }
        vol->private_volume = v.get(), vol->ops = volume_ops();
        v->tree.root->live = true;
        if ((r = publish_vnode(vol, ROOT, v->tree.root, node_ops(), S_IFDIR, 0))) return r;
        *root = ROOT;
        try { v->watcher = std::thread(keep_looking, vol); }
        catch (...) { syslog(LOG_ERR, "sfshare: open windows will not follow changes made on the Mac"); }
        v.release();
        return 0;
    });
}

static status_t std_ops(int32 op, ...) { return op == B_MODULE_INIT || op == B_MODULE_UNINIT ? 0 : fail(EINVAL); }

static file_system_module_info *module() {
    static file_system_module_info m;
    m.info.name = "file_systems/sfshare" B_CURRENT_FS_API_VERSION;
    m.info.std_ops = std_ops;
    m.short_name = "sfshare", m.pretty_name = "Mac folders";
    m.mount = fs_mount;
    return &m;
}
extern "C" { __attribute__((visibility("default"))) module_info *modules[] = {(module_info *)module(), nullptr}; }
