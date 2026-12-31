// SPDX-License-Identifier: GPL-3.0-only
// The Haiku file system (tools/haiku/sfshare_haiku.cpp) without Haiku: a small stand-in for its kernel keeps the numbered
// files, as the real one does, and checks that every reference is given back. The server is the real src/dav.c.
#include "../../tools/haiku/sfshare_haiku.cpp"
extern "C" {
#include "../../src/dav.h"
}
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

static std::atomic<int> checks, failures;
#define CHECK(x) (checks++, (x) ? (void)0 : (void)(failures++, printf("FAIL line %d: %s\n", __LINE__, #x)))
#define EQ(a, b) eq(__LINE__, #a, (long long)(a), (long long)(b))
static void eq(int line, const char *what, long long a, long long b) {
    checks++;
    if (a != b) failures++, printf("FAIL line %d: %s is %lld, not %lld\n", line, what, a, b);
}
#define ERR(a, e) EQ(a, fail(e))

/* ---- the stand-in kernel ---- */
struct Vnode { fs_vnode n; int refs = 0; bool busy = false, removed = false; };
static std::mutex kmu;
static std::condition_variable kcv;
static std::map<ino_t, Vnode> vnodes;
static fs_volume vol;
static bool unmounting;
static size_t keep = 8; // this many unused vnodes stay around
static std::atomic<int> created, removed, moved;
static std::atomic<ino_t> changed_in, changed_id;

// Windows as Tracker shows them: read once, then only what Haiku is told. Files are known by number.
static std::mutex wmu;
static std::map<ino_t, std::map<ino_t, string>> windows;
static std::map<ino_t, int> stats;
static int told_twice;
static void tell(ino_t dir, ino_t id, const char *name) {
    std::unique_lock<std::mutex> l(wmu);
    auto w = windows.find(dir);
    if (w == windows.end()) return;
    if (!w->second.count(id) == !name) told_twice++;
    if (name) w->second[id] = name;
    else w->second.erase(id);
}

static void drop(ino_t id, std::unique_lock<std::mutex> &l) { // calls the file system without the lock, as the kernel does
    Vnode &v = vnodes[id];
    v.busy = true;
    fs_vnode n = v.n;
    bool gone = v.removed;
    l.unlock();
    (gone ? n.ops->remove_vnode : n.ops->put_vnode)(&vol, &n, false);
    l.lock();
    vnodes.erase(id);
    kcv.notify_all();
}
extern "C" {
status_t publish_vnode(fs_volume *, ino_t id, void *node, fs_vnode_ops *ops, int, uint32) {
    std::unique_lock<std::mutex> l(kmu);
    if (vnodes.count(id)) return fail(EINVAL);
    vnodes[id].n = {node, ops}, vnodes[id].refs = 1;
    return 0;
}
status_t get_vnode(fs_volume *, ino_t id, void **node) {
    std::unique_lock<std::mutex> l(kmu);
    kcv.wait(l, [&] { auto v = vnodes.find(id); return v == vnodes.end() || !v->second.busy; });
    auto v = vnodes.find(id);
    if (v == vnodes.end()) {
        vnodes[id].busy = true;
        l.unlock();
        fs_vnode n;
        int type;
        uint32 flags;
        status_t r = vol.ops->get_vnode(&vol, id, &n, &type, &flags, false);
        l.lock();
        if (r) { vnodes.erase(id), kcv.notify_all(); return r; }
        vnodes[id].n = n, vnodes[id].busy = false;
        kcv.notify_all();
        v = vnodes.find(id);
    }
    v->second.refs++;
    if (node) *node = v->second.n.private_node;
    return 0;
}
status_t put_vnode(fs_volume *, ino_t id) {
    std::unique_lock<std::mutex> l(kmu);
    Vnode &v = vnodes.at(id);
    if (v.refs <= 0) { CHECK(!"one reference too many given back"); return 0; }
    if (--v.refs) return 0;
    if (v.removed) { drop(id, l); return 0; }
    if (unmounting) { drop(id, l); return 0; }
    size_t idle = 0;
    ino_t oldest = 0;
    for (auto &o : vnodes)
        if (!o.second.refs && !o.second.busy && !idle++) oldest = o.first;
    if (idle > keep) drop(oldest, l);
    return 0;
}
status_t remove_vnode(fs_volume *, ino_t id) {
    std::unique_lock<std::mutex> l(kmu);
    auto v = vnodes.find(id);
    if (v == vnodes.end()) return fail(ENOENT);
    v->second.removed = true;
    return 0;
}
status_t notify_entry_created(dev_t, ino_t dir, const char *name, ino_t id) { created++, tell(dir, id, name); return 0; }
status_t notify_entry_removed(dev_t, ino_t dir, const char *, ino_t id) { removed++, tell(dir, id, nullptr); return 0; }
status_t notify_entry_moved(dev_t, ino_t from, const char *, ino_t to, const char *name, ino_t id) {
    moved++, tell(from, id, nullptr), tell(to, id, name);
    return 0;
}
status_t notify_stat_changed(dev_t, ino_t dir, ino_t id, uint32) {
    changed_in = dir, changed_id = id;
    std::unique_lock<std::mutex> l(wmu);
    if (windows.count(dir)) stats[id]++;
    return 0;
}
}

/* ---- what programs do, by path ---- */
struct Ref { // to a vnode
    ino_t id = 0;
    int r = 0;
    fs_vnode n{nullptr, nullptr};
    Ref() {}
    Ref(const Ref &) = delete;
    explicit Ref(const string &path) {
        id = ROOT, get_vnode(&vol, id, nullptr), load();
        std::stringstream s(path);
        for (string part; std::getline(s, part, '/');) {
            if (part.empty()) continue;
            ino_t next;
            r = n.ops->lookup(&vol, &n, part.c_str(), &next);
            put_vnode(&vol, id);
            id = r ? 0 : next;
            if (r) return;
            load();
        }
    }
    void load() { std::unique_lock<std::mutex> l(kmu); n = vnodes.at(id).n; }
    ~Ref() { if (id) put_vnode(&vol, id); }
};
static string leaf(const string &p) { return p.substr(p.rfind('/') + 1); }
static string up(const string &p) { return p.substr(0, p.rfind('/')); }

struct File {
    Ref ref;
    void *c = nullptr;
    int r;
    explicit File(const string &path, int mode, bool late = false) : ref(path) { // late: it appeared after Haiku looked
        r = ref.r;
        if (!r && late) put_vnode(&vol, ref.id), ref.id = 0, r = fail(ENOENT);
        if (r == fail(ENOENT) && (mode & O_CREAT)) {
            Ref dir(up(path));
            if ((r = dir.r)) return;
            if (!(r = dir.n.ops->create(&vol, &dir.n, leaf(path).c_str(), mode, 0644, &c, &ref.id))) ref.load();
            else ref.id = 0;
        } else if (!r) r = (mode & O_CREAT) && (mode & O_EXCL) ? fail(EEXIST) : ref.n.ops->open(&vol, &ref.n, mode, &c);
    }
    int write(const string &s, off_t at) {
        size_t n = s.size();
        int e = ref.n.ops->write(&vol, &ref.n, c, at, s.data(), &n);
        return e ? e : (int)n;
    }
    string read() {
        string out(1 << 16, 0);
        size_t n = out.size();
        int e = ref.n.ops->read(&vol, &ref.n, c, 0, &out[0], &n);
        out.resize(e ? 0 : n);
        return e ? "error" : out;
    }
    int size(off_t n) { struct stat st; st.st_size = n; return ref.n.ops->write_stat(&vol, &ref.n, &st, B_STAT_SIZE); }
    int sync() { return ref.n.ops->fsync(&vol, &ref.n, false); }
    int close() {
        if (r || !c) return r;
        int e = ref.n.ops->close(&vol, &ref.n, c);
        ref.n.ops->free_cookie(&vol, &ref.n, c), c = nullptr;
        return e;
    }
    ~File() { close(); }
};
static int put(const string &path, const string &s, int mode = O_WRONLY | O_CREAT | O_TRUNC) {
    File f(path, mode);
    if (f.r) return f.r;
    int r = f.write(s, 0);
    int c = f.close();
    return r < 0 ? r : c;
}
static string get(const string &path) { File f(path, O_RDONLY); return f.r ? "?" : f.read(); }
static int stat_of(const string &path, struct stat &st) { Ref v(path); return v.r ? v.r : v.n.ops->read_stat(&vol, &v.n, &st); }
static int there(const string &path) { struct stat st; return stat_of(path, st); }
static int make_dir(const string &p) { Ref d(up(p)); return d.r ? d.r : d.n.ops->create_dir(&vol, &d.n, leaf(p).c_str(), 0755); }
static int del(const string &p) { Ref d(up(p)); return d.r ? d.r : d.n.ops->unlink(&vol, &d.n, leaf(p).c_str()); }
static int del_dir(const string &p) { Ref d(up(p)); return d.r ? d.r : d.n.ops->remove_dir(&vol, &d.n, leaf(p).c_str()); }
static int move(const string &a, const string &b) {
    Ref d(up(a)), e(up(b));
    return d.r ? d.r : e.r ? e.r : d.n.ops->rename(&vol, &d.n, leaf(a).c_str(), &e.n, leaf(b).c_str());
}
static int names(const string &path, std::map<string, ino_t> &out, size_t room = 4096) {
    Ref d(path);
    void *c;
    int r = d.r ? d.r : d.n.ops->open_dir(&vol, &d.n, &c);
    if (r) return r;
    std::vector<uint64_t> buf(room / 8);
    for (;;) {
        uint32 n = 1000;
        if ((r = d.n.ops->read_dir(&vol, &d.n, c, (struct dirent *)buf.data(), room, &n)) || !n) break;
        char *p = (char *)buf.data();
        for (uint32 i = 0; i < n; i++) {
            struct dirent *e = (struct dirent *)p;
            CHECK(out.emplace(p + offsetof(struct dirent, d_name), e->d_ino).second);
            p += e->d_reclen;
        }
    }
    d.n.ops->close_dir(&vol, &d.n, c), d.n.ops->free_dir_cookie(&vol, &d.n, c);
    return r;
}

static string base, root;
static void spit(const string &p, const string &s) { std::ofstream f(p, std::ios::binary | std::ios::trunc); f << s; }
static string slurp(const string &p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return f ? s.str() : "?"; }
static bool exists(const string &p) { struct stat st; return !lstat(p.c_str(), &st); }
static void expire() { usleep(150000); } // see attr_ms in main

/* ---- the tests ---- */
static void basics() {
    struct stat st;
    spit(root + "/hello", "from the Mac");
    CHECK(get("/hello") == "from the Mac");
    EQ(stat_of("/hello", st), 0), EQ(st.st_size, 12), CHECK(S_ISREG(st.st_mode));
    ERR(there("/nope"), ENOENT);
    EQ(make_dir("/d"), 0), ERR(make_dir("/d"), EEXIST);
    EQ(put("/d/a", "one"), 0);
    CHECK(slurp(root + "/d/a") == "one");
    { Ref d("/d"), a("/d/a"); EQ(changed_in, d.id), EQ(changed_id, a.id); }
    EQ(created, 2);
    { File f("/d/a", O_WRONLY | O_CREAT | O_EXCL); ERR(f.r, EEXIST); }
    { File f("/d/a", O_WRONLY | O_APPEND); f.write("two", 0), f.write("three", 0); EQ(f.close(), 0); }
    CHECK(slurp(root + "/d/a") == "onetwothree");
    { File f("/d/a", O_RDWR); EQ(f.write("TWO", 3), 3); EQ(f.size(6), 0); EQ(f.sync(), 0); CHECK(slurp(root + "/d/a") == "oneTWO"); }
    { File f("/d/a", O_RDWR); EQ(f.ref.n.ops->set_flags(&vol, &f.ref.n, f.c, O_APPEND), 0); f.write("!", 0); }
    CHECK(slurp(root + "/d/a") == "oneTWO!");
    { Ref v("/d/a"); st.st_size = 3; EQ(v.n.ops->write_stat(&vol, &v.n, &st, B_STAT_SIZE), 0); } // not open: saved at once
    CHECK(slurp(root + "/d/a") == "one");
    EQ(put("/d/a", ""), 0);
    CHECK(slurp(root + "/d/a").empty());
    ERR(del("/d"), EISDIR), ERR(del_dir("/d/a"), ENOTDIR), ERR(del_dir("/d"), ENOTEMPTY);
    { File f("/d", O_RDONLY); EQ(f.r, 0); CHECK(f.read() == "error"); } // a folder opened as a file
    { File f("/d", O_WRONLY); ERR(f.r, EISDIR); }
    { Ref v("/d/a"), p("/d/.."), q("/d/."), d("/d"); EQ(p.id, ROOT), EQ(q.id, d.id);
      char name[8]; EQ(v.n.ops->get_vnode_name(&vol, &v.n, name, sizeof name), 0); CHECK(!strcmp(name, "a")); }
    EQ(move("/d/a", "/d/b"), 0), EQ(moved, 1);
    EQ(del("/d/b"), 0), EQ(del_dir("/d"), 0), EQ(removed, 2);
    CHECK(!exists(root + "/d"));
    { Ref v("/hello"); EQ(v.n.ops->read_stat(&vol, &v.n, &st), 0);
      EQ(v.n.ops->write_stat(&vol, &v.n, &st, B_STAT_MODE | B_STAT_UID | B_STAT_MODIFICATION_TIME), 0);
      st.st_mode ^= 0111; ERR(v.n.ops->write_stat(&vol, &v.n, &st, B_STAT_MODE), EPERM); }
    struct fs_info info;
    EQ(vol.ops->read_fs_info(&vol, &info), 0);
}
static void folders() {
    EQ(make_dir("/many"), 0);
    for (int i = 0; i < 300; i++) spit(root + "/many/file number " + std::to_string(i), "x");
    std::map<string, ino_t> a, b;
    EQ(names("/many", a), 0), EQ(names("/many", b, 64), 0); // room for hardly one name at a time
    EQ(a.size(), 302);
    CHECK(a == b);
    struct stat st;
    EQ(stat_of("/many/file number 7", st), 0);
    EQ(st.st_ino, a["file number 7"]);
    EQ(a[".."], ROOT);
    { Ref d("/many"); void *c; alignas(8) char tiny[8]; uint32 n = 1; EQ(d.n.ops->open_dir(&vol, &d.n, &c), 0);
      EQ(d.n.ops->read_dir(&vol, &d.n, c, (struct dirent *)tiny, sizeof tiny, &n), B_BUFFER_OVERFLOW); d.n.ops->free_dir_cookie(&vol, &d.n, c); }
    for (int i = 0; i < 300; i++) EQ(del("/many/file number " + std::to_string(i)), 0);
    EQ(del_dir("/many"), 0);
}
static void open_files() {
    struct stat st;
    { // deleted while open: goes on working, comes back nowhere
        File f("/gone", O_RDWR | O_CREAT);
        f.write("data", 0);
        EQ(del("/gone"), 0);
        ERR(there("/gone"), ENOENT);
        CHECK(f.read() == "data");
        EQ(f.ref.n.ops->read_stat(&vol, &f.ref.n, &st), 0), EQ(st.st_size, 4);
        EQ(f.size(2), 0);
        CHECK(f.read() == "da");
        EQ(put("/gone", "another"), 0);
        f.write("old", 0);
        EQ(f.close(), 0);
    }
    CHECK(slurp(root + "/gone") == "another");
    { // renamed while open, together with the folder above
        EQ(make_dir("/x"), 0);
        File f("/x/f", O_RDWR | O_CREAT);
        f.write("moving", 0);
        EQ(move("/x/f", "/x/g"), 0), EQ(move("/x", "/y"), 0);
        EQ(f.close(), 0);
    }
    CHECK(slurp(root + "/y/g") == "moving");
    ERR(there("/x"), ENOENT), ERR(there("/y/f"), ENOENT);
    { // replaced by a rename while open
        EQ(put("/y/new", "new"), 0);
        File f("/y/g", O_RDWR);
        EQ(move("/y/new", "/y/g"), 0);
        f.write("lost", 0);
        f.close();
    }
    CHECK(slurp(root + "/y/g") == "new");
    { // created although it is there already
        ino_t id = Ref("/y/g").id;
        { File f("/y/g", O_RDWR | O_CREAT, true); EQ(f.r, 0), EQ(f.ref.id, id); CHECK(f.read() == "new"); }
        { File f("/y/g", O_RDWR | O_CREAT | O_TRUNC, true); EQ(f.r, 0), EQ(f.ref.id, id); f.write("anew", 0); EQ(f.close(), 0); }
        CHECK(slurp(root + "/y/g") == "anew");
        { File f("/y/g", O_RDWR | O_CREAT | O_EXCL, true); ERR(f.r, EEXIST); }
    }
    { // a size that cannot be must not cost the contents
        File f("/y/g", O_RDWR);
        ERR(f.size(-1), EINVAL);
        CHECK(f.read() == "anew");
        f.write("A", 0);
        EQ(f.close(), 0);
        CHECK(slurp(root + "/y/g") == "Anew");
    }
    { // cut by name while somebody reads it, and refused: the reader must not see it, nor a later writer save it
        File reader("/y/g", O_RDONLY);
        chmod((root + "/y").c_str(), 0555);
        Ref v("/y/g");
        st.st_size = 0;
        CHECK(v.n.ops->write_stat(&vol, &v.n, &st, B_STAT_SIZE) < 0);
        chmod((root + "/y").c_str(), 0755);
        CHECK(reader.read() == "Anew");
        File f("/y/g", O_RDWR);
        EQ(f.write("a", 0), 1);
        EQ(f.close(), 0);
        CHECK(slurp(root + "/y/g") == "anew");
    }
    ERR(move("/y", "/y/sub"), EINVAL);
    EQ(make_dir("/z"), 0), ERR(move("/z", "/y"), ENOTEMPTY), ERR(move("/y/g", "/z"), EISDIR), ERR(move("/z", "/y/g"), ENOTDIR);
    EQ(del("/y/g"), 0), EQ(move("/z", "/y"), 0), EQ(del_dir("/y"), 0), EQ(del("/gone"), 0);
}
static void mac_changes() {
    struct stat a, b;
    { // both sides change it: the program hears it, the Mac's version stays
        File f("/c", O_RDWR | O_CREAT);
        f.write("first", 0), EQ(f.sync(), 0);
        f.write("mine!", 0);
        spit(root + "/c", "from the Mac");
        ERR(f.close(), ESTALE);
    }
    CHECK(slurp(root + "/c") == "from the Mac");
    // A file becomes a folder: a new number, and the old one is no use any more.
    Ref old("/c");
    EQ(stat_of("/c", a), 0);
    unlink((root + "/c").c_str()), mkdir((root + "/c").c_str(), 0755), spit(root + "/c/in", "x");
    expire();
    EQ(stat_of("/c", b), 0);
    CHECK(S_ISDIR(b.st_mode) && a.st_ino != b.st_ino);
    void *c;
    ERR(old.n.ops->open(&vol, &old.n, O_RDONLY, &c), ENOENT);
    // Deleted on the Mac, made again here.
    Ref dir("/c");
    unlink((root + "/c/in").c_str()), rmdir((root + "/c").c_str());
    expire();
    EQ(make_dir("/c"), 0);
    EQ(stat_of("/c", a), 0);
    CHECK(a.st_ino != b.st_ino);
    ERR(dir.n.ops->create_dir(&vol, &dir.n, "sub", 0755), ENOENT); // the folder this stood for is gone
    EQ(del_dir("/c"), 0);
}
static ino_t open_window(const string &path) { // the way Tracker does it
    File f(path, O_RDONLY);
    EQ(f.r, 0);
    { std::unique_lock<std::mutex> l(wmu); windows[f.ref.id]; }
    std::map<string, ino_t> now;
    EQ(names(path, now), 0);
    std::unique_lock<std::mutex> l(wmu);
    for (auto &n : now) if (n.first != "." && n.first != "..") windows[f.ref.id][n.second] = n.first;
    return f.ref.id;
}
static bool window_is_right(ino_t id, const string &path) {
    std::map<string, ino_t> now;
    if (names(path, now)) return false;
    std::map<ino_t, string> want;
    for (auto &n : now) if (n.first != "." && n.first != "..") want[n.second] = n.first;
    std::unique_lock<std::mutex> l(wmu);
    return windows[id] == want;
}
static bool shows(ino_t id, const string &path, std::vector<string> want) { // soon
    for (int i = 0; i < 40; i++, usleep(100000)) {
        std::vector<string> have;
        {
            std::unique_lock<std::mutex> l(wmu);
            for (auto &n : windows[id]) have.push_back(n.second);
        }
        std::sort(have.begin(), have.end());
        if (have == want && window_is_right(id, path)) return true;
    }
    return false;
}
static size_t watched() { Lock l(of(&vol).tree.mu); return of(&vol).watches.size(); }
static void open_windows() {
    string mac = root + "/w";
    EQ(make_dir("/w"), 0);
    spit(mac + "/a", "1"), spit(mac + "/b", "2");
    size_t before = watched();
    { std::map<string, ino_t> n; EQ(names("/w", n), 0); }
    EQ(watched(), before); // `ls` is not a window
    ino_t w = open_window("/w");
    EQ(watched(), before + 1);
    CHECK(shows(w, "/w", {"a", "b"}));
    // Made, deleted, renamed and changed on the Mac.
    spit(mac + "/c", "3"), unlink((mac + "/a").c_str());
    CHECK(shows(w, "/w", {"b", "c"}));
    rename((mac + "/b").c_str(), (mac + "/d").c_str()), mkdir((mac + "/sub").c_str(), 0755);
    CHECK(shows(w, "/w", {"c", "d", "sub"}));
    struct stat st;
    EQ(stat_of("/w/c", st), 0);
    auto told = [&] { std::unique_lock<std::mutex> l(wmu); return stats[st.st_ino]; };
    int n = told();
    usleep(400000);
    EQ(told(), n); // nothing happened, nothing is said
    spit(mac + "/c", "longer now");
    for (int i = 0; i < 40 && told() == n; i++) usleep(100000);
    CHECK(told() > n);
    EQ(stat_of("/w/c", st), 0), EQ(st.st_size, 10);
    // A file becomes a folder. A name deleted on the Mac is made again here at once: listed one time, not two.
    unlink((mac + "/c").c_str()), mkdir((mac + "/c").c_str(), 0755);
    CHECK(shows(w, "/w", {"c", "d", "sub"}));
    for (int i = 0; i < 20; i++) {
        unlink((mac + "/d").c_str()), expire();
        EQ(put("/w/d", "again"), 0);
        std::unique_lock<std::mutex> l(wmu);
        EQ(windows[w].size(), 3);
    }
    EQ(del("/w/d"), 0), EQ(move("/w/c", "/w/e"), 0), EQ(make_dir("/w/f"), 0);
    CHECK(shows(w, "/w", {"e", "f", "sub"}));
    // Renamed onto another file, here and on the Mac.
    EQ(put("/w/g", "g"), 0), EQ(put("/w/h", "h"), 0), EQ(move("/w/g", "/w/h"), 0);
    { std::unique_lock<std::mutex> l(wmu); EQ(windows[w].size(), 4); }
    spit(mac + "/g", "g"), rename((mac + "/g").c_str(), (mac + "/h").c_str());
    CHECK(shows(w, "/w", {"e", "f", "h", "sub"}));
    // Deleted on the Mac while it is open here: a new file of that name has another number, and the old one can still be read.
    {
        File f("/w/h", O_RDWR);
        f.write("mine", 0);
        unlink((mac + "/h").c_str());
        CHECK(shows(w, "/w", {"e", "f", "sub"}));
        spit(mac + "/h", "another");
        CHECK(shows(w, "/w", {"e", "f", "h", "sub"}));
        Ref now("/w/h");
        CHECK(now.id != f.ref.id);
        CHECK(f.read() == "mine");
        ERR(f.close(), ESTALE);
        CHECK(slurp(mac + "/h") == "another");
    }
    EQ(del("/w/h"), 0);
    rmdir((mac + "/f").c_str());
    CHECK(shows(w, "/w", {"e", "sub"}));
    EQ(make_dir("/w/f"), 0);
    CHECK(shows(w, "/w", {"e", "f", "sub"}));
    // Many other names make the add-on forget what it does not need. What a window shows is needed.
    {
        std::map<string, ino_t> was, now;
        EQ(names("/w", was), 0);
        for (int i = 0; i < 60; i++) spit(mac + "/sub/" + std::to_string(i), "");
        size_t limit;
        { Lock l(of(&vol).tree.mu); limit = of(&vol).tree.limit, of(&vol).tree.limit = of(&vol).tree.all.size() + 5; }
        { std::map<string, ino_t> n; EQ(names("/w/sub", n), 0), EQ(n.size(), 62); }
        { Lock l(of(&vol).tree.mu); of(&vol).tree.limit = limit; }
        EQ(names("/w", now), 0);
        CHECK(was == now);
        usleep(300000);
        CHECK(shows(w, "/w", {"e", "f", "sub"}));
    }
    EQ(told_twice, 0);
    // Several programs here in the same few names: everything is told once.
    {
        std::atomic<bool> stop{false};
        std::vector<std::thread> t;
        for (unsigned i = 0; i < 6; i++) t.emplace_back([&, i] {
            std::mt19937 rnd(10 + i);
            while (!stop) {
                string p = "/w/y" + std::to_string(rnd() % 3), q = "/w/y" + std::to_string(rnd() % 3);
                switch (rnd() % 4) { case 0: put(p, "h"); break; case 1: del(p), del_dir(p); break; case 2: make_dir(p); break; default: move(p, q); }
            }
        });
        usleep(3000000);
        stop = true;
        for (auto &x : t) x.join();
        EQ(told_twice, 0);
        CHECK(window_is_right(w, "/w"));
        for (int i = 0; i < 3; i++) { string p = "/w/y" + std::to_string(i); del(p), del_dir(p); }
    }
    // Both sides at once, in the same names.
    std::atomic<bool> stop{false};
    std::thread there([&] {
        std::mt19937 rnd(1);
        while (!stop) {
            string p = mac + "/x" + std::to_string(rnd() % 6), q = mac + "/x" + std::to_string(rnd() % 6);
            switch (rnd() % 3) { case 0: spit(p, "m"); break; case 1: unlink(p.c_str()); break; default: rename(p.c_str(), q.c_str()); }
            usleep(rnd() % 20000);
        }
    });
    std::vector<std::thread> here;
    for (unsigned t = 0; t < 2; t++) here.emplace_back([&, t] {
        std::mt19937 rnd(2 + t);
        while (!stop) {
            string p = "/w/x" + std::to_string(rnd() % 6), q = "/w/x" + std::to_string(rnd() % 6);
            switch (rnd() % 3) { case 0: put(p, "h"); break; case 1: del(p); break; default: move(p, q); }
            usleep(rnd() % 20000);
        }
    });
    int wrong = 0;
    for (int round = 0; round < 6; round++) { usleep(700000); if (!window_is_right(w, "/w")) wrong++; }
    stop = true, there.join();
    for (auto &t : here) t.join();
    bool right = false;
    for (int i = 0; i < 40 && !(right = window_is_right(w, "/w")); i++) usleep(100000);
    CHECK(right);
    if (!right) {
        std::map<string, ino_t> now;
        names("/w", now);
        for (auto &n : now) printf("  there: %s %lld\n", n.first.c_str(), (long long)n.second);
        std::unique_lock<std::mutex> l(wmu);
        for (auto &n : windows[w]) printf("  shown: %s %lld\n", n.second.c_str(), (long long)n.first);
    }
    printf("  behind in %d of 6 looks while both sides were busy\n", wrong);
    // A folder that takes long to list: names still show up soon.
    { Lock l(of(&vol).tree.mu); of(&vol).watch_of(of(&vol).tree.all.at(w))->cost = 60; }
    spit(mac + "/late", "x");
    for (int i = 0; i < 40 && !(right = window_is_right(w, "/w")); i++) usleep(100000);
    CHECK(right);
    of(&vol).most_names = 3;
    for (int i = 0; i < 4; i++) spit(mac + "/sub/a" + std::to_string(i), "");
    { size_t had = watched(); open_window("/w/sub"); EQ(watched(), had); } // too many names
    of(&vol).most_names = 10000;
    // Only so many are watched. One that is deleted on the Mac is dropped.
    for (int i = 0; i < 20; i++) { string d = "/w/n" + std::to_string(i); EQ(make_dir(d), 0); open_window(d); }
    EQ(watched(), 16);
    if (system(("rm -rf '" + mac + "'").c_str())) CHECK(!"rm");
    for (int i = 0; i < 40 && watched() > before; i++) usleep(100000);
    CHECK(watched() <= before);
    std::unique_lock<std::mutex> l(wmu);
    windows.clear();
}
// Programs at once in a few names, the pattern that hangs userlandfs's FUSE layer. Whatever they answer, nothing may
// hang or crash, and only errors that make sense may come out.
static void together() {
    std::atomic<bool> stop{false};
    std::atomic<long long> ops{0};
    std::vector<std::thread> t;
    auto ok_ = [&](unsigned what, int r) {
        ops++;
        for (int e : {0, ENOENT, EEXIST, ENOTEMPTY, EISDIR, ENOTDIR, ESTALE, EINVAL})
            if (r == fail(e)) return;
        if (what == 3 && r == fail(EACCES)) return; // the server's word for moving something onto a folder it is in
        if (r < 0) failures++, printf("FAIL: together: operation %u: %s\n", what, sf::error_text(r));
    };
    for (int i = 0; i < 8; i++)
        t.emplace_back([&, i] {
            std::mt19937 rnd((unsigned)(i + getpid() * 16));
            const string n[] = {"/t0", "/t1", "/t2", "/t0/a", "/t1/a", "/t1/b", "/t0/a/b"};
            auto any = [&] { return n[rnd() % 7]; };
            unsigned what = 0;
            auto ok = [&](int r) { ok_(what, r); };
            while (!stop) {
                switch (what = rnd() % 10) {
                    case 0: ok(make_dir(any())); break;
                    case 1: ok(del_dir(any())); break;
                    case 2: ok(del(any())); break;
                    case 3: ok(move(any(), any())); break;
                    case 4: {
                        File f(any(), O_RDWR | O_CREAT | O_TRUNC, rnd() & 1);
                        if (!f.r) f.write("text", 0);
                        ok(f.close());
                        break;
                    }
                    case 5: { File f(any(), O_RDONLY); ok(f.r); if (!f.r) f.read(); break; }
                    case 6: { std::map<string, ino_t> m; ok(names(any(), m)); break; }
                    case 7: { std::map<string, ino_t> m; ok(names("/", m)); break; }
                    default: ok(there(any()));
                }
            }
        });
    // Each of these has names of its own, which must always do as told.
    for (int i = 0; i < 3; i++)
        t.emplace_back([&, i] {
            for (int k = 0; !stop; k++) {
                string d = "/own" + std::to_string(i), f = d + "/f" + std::to_string(k);
                EQ(make_dir(d), 0), ERR(make_dir(d), EEXIST), EQ(put(f, f), 0);
                EQ(move(f, d + "/g"), 0), CHECK(get(d + "/g") == f), ERR(there(f), ENOENT);
                EQ(del(d + "/g"), 0), EQ(del_dir(d), 0);
            }
        });
    long long last = 0;
    for (int s = 0; s < 40; s++) {
        usleep(250000);
        if (s % 12 == 11) { // three seconds without anything done is a hang
            if (ops == last) { printf("FAIL: together: stuck after %lld operations\n", last); fflush(stdout); _exit(1); }
            last = ops;
        }
    }
    stop = true;
    for (auto &x : t) x.join();
    printf("  %lld operations\n", ops.load());
    CHECK(ops > 500);
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s EMPTY_FOLDER [TEST...]\n", argv[0]), 2;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    base = argv[1], root = base + "/root";
    mkdir(root.c_str(), 0755);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 64) || getsockname(s, (struct sockaddr *)&a, &n)) abort();
    std::thread([=] {
        for (int fd; (fd = accept(s, nullptr, nullptr)) >= 0;) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            dav_start(fd, root.c_str());
        }
    }).detach();

    file_system_module_info *m = (file_system_module_info *)modules[0];
    string args = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/ --staging=" + base + "/staging";
    ino_t top = 0;
    vol.id = 7;
    EQ(m->mount(&vol, nullptr, 0, "nonsense", &top), fail(EINVAL));
    EQ(m->mount(&vol, nullptr, 0, args.c_str(), &top), 0);
    if (failures) return 1;
    const_cast<sf::Options &>(of(&vol).share.options()).attr_ms = 100;
    static const struct { const char *name; void (*run)(); } tests[] = {
        {"basics", basics}, {"folders", folders}, {"open files", open_files}, {"changes on the Mac", mac_changes}, {"open windows", open_windows}, {"together", together}};
    for (auto &t : tests) {
        if (argc > 2 && std::none_of(argv + 2, argv + argc, [&](char *x) { return !strcmp(x, t.name); })) continue;
        int f = failures;
        long long at = sf::now_ms();
        t.run();
        printf("%s: %s (%lld ms)\n", t.name, failures == f ? "ok" : "FAILED", sf::now_ms() - at);
    }
    if (!argv[2]) { open_window("/"); CHECK(watched() > 0); } // and unmounting copes with it
    stop_looking(of(&vol)); // unmounting does this
    { // every reference is back, and what Haiku lets go of is forgotten
        std::unique_lock<std::mutex> l(kmu);
        std::vector<ino_t> ids;
        for (auto &v : vnodes) { ids.push_back(v.first); EQ(v.second.refs, v.first == ROOT ? 1 : 0); }
        for (ino_t id : ids) if (id != ROOT) drop(id, l);
    }
    Tree &t = of(&vol).tree;
    for (auto &e : t.all) { EQ(e.second->pins, 0); CHECK(e.second == t.root || t.find(e.second->parent, e.second->name) == e.second); CHECK(e.second->open.empty() && !e.second->moving && t.linked(e.second)); }
    t.prune(t.root);
    EQ(t.all.size(), 1);
    unmounting = true;
    EQ(vol.ops->unmount(&vol), 0);
    EQ(vnodes.size(), 0); // Haiku unloads the code next: a top folder left behind would crash its kernel
    printf("SFSHARE %s: %d checks, %d failed\n", failures ? "FAILED" : "OK", checks.load(), failures.load());
    return failures != 0;
}
