// SPDX-License-Identifier: GPL-3.0-only
// The shared-folder client: HTTP, WebDAV, caching and local staging of writes. No FUSE in here, so tests can drive it
// directly (tests/sfshare/check_sfshare.cpp). sfshare.cpp puts it behind FUSE.
//
// It speaks only what src/dav.c serves, and works around what that server does not offer:
//   - PUT replaces a whole file (there are no partial writes), so an opened-for-writing file is edited in a local
//     temporary file and uploaded on close or fsync. The server writes a temporary file and renames it over the old one
//     only when every byte arrived, so a broken upload never damages the Mac's copy.
//     Every upload names the version it replaces (If-Match), so one made on the Mac meanwhile is never overwritten.
//   - DELETE removes folders with everything in them, so rmdir lists the folder first and refuses unless it is empty.
//   - MOVE deletes an existing destination first, whatever it is, so rename asks with "Overwrite: F" and only allows
//     the overwrite after checking that POSIX would, and that the two names are not one file.
//   - It closes connections idle for 60 s, and any past 16 at once, so connections are few and proven before a change.
//
// Every function returns 0 (or a byte count) or a negative error: fail(errno).
#pragma once
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pwd.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <list>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 // the program ignores SIGPIPE as well
#endif

namespace sf {

// Haiku's error codes are negative already, and its FUSE layer takes them as they are.
constexpr int fail(int e) { return e < 0 ? e : -e; }
inline const char *error_text(int r) { return strerror(ENOENT < 0 ? r : -r); }

using std::string;
typedef std::unique_lock<std::mutex> Lock;

inline long long now_ms() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

struct Options {
    string host = "10.0.2.2";      // the emulator's gateway address; numeric only
    int port = 80;
    string staging;                // folder for temporary files and for "unsaved" copies
    int connect_ms = 10000;        // to open a connection
    int stall_ms = 30000;          // without a single byte moving
    int attr_ms = 2000;            // how long names, sizes and times may be reused
    int down_ms = 2000;            // after a failed connect, fail lookups at once for this long
    size_t cache_blocks = 512;     // of BLOCK bytes: 32 MiB
    const std::atomic<bool> *stop = nullptr; // once set, a file's contents stop moving with EINTR
};

/* ---- text helpers ---- */
inline int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
inline string encode_path(const string &path) {
    static const char hx[] = "0123456789ABCDEF";
    string out;
    for (unsigned char c : path) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-_.~/", c)) out += (char)c;
        else out += '%', out += hx[c >> 4], out += hx[c & 15];
    }
    return out;
}
inline bool decode(const string &in, string &out) {
    out.clear();
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] != '%') { out += in[i]; continue; }
        int a = i + 2 < in.size() ? hexval((unsigned char)in[i + 1]) : -1, b = a < 0 ? -1 : hexval((unsigned char)in[i + 2]);
        if (b < 0 || !(a | b)) return false;
        out += (char)(a << 4 | b), i += 2;
    }
    return true;
}
inline string unescape_xml(const string &in) {
    static const struct { const char *name; char c; } ents[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    string out;
    for (size_t i = 0; i < in.size(); i++) {
        bool hit = false;
        if (in[i] == '&')
            for (auto &e : ents)
                if (!in.compare(i, strlen(e.name), e.name)) { out += e.c, i += strlen(e.name) - 1, hit = true; break; }
        if (!hit) out += in[i];
    }
    return out;
}
inline string parent_of(const string &p) {
    size_t s = p.rfind('/');
    return s == 0 || s == string::npos ? "/" : p.substr(0, s);
}
inline string leaf_of(const string &p) { return p.substr(p.rfind('/') + 1); }
inline string join(const string &dir, const string &name) { return dir == "/" ? "/" + name : dir + "/" + name; }
inline string first_part(const string &p) { return p.substr(1, p.find('/', 1) - 1); }
inline bool under(const string &p, const string &top) { // p is top or inside it
    return !p.compare(0, top.size(), top) && (p.size() == top.size() || p[top.size()] == '/');
}
inline bool parse_number(const string &s, long long &out) {
    if (s.empty() || s.size() > 18 || s.find_first_not_of("0123456789") != string::npos) return false;
    out = atoll(s.c_str());
    return true;
}
inline time_t parse_date(const string &s) { // "Sun, 06 Nov 1994 08:49:37 GMT"
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = {0};
    int d, y, H, M, S;
    if (sscanf(s.c_str(), "%*3s, %d %3s %d %d:%d:%d", &d, m, &y, &H, &M, &S) != 6) return 0;
    const char *at = strstr(mon, m);
    int mo = at && strlen(m) == 3 ? (int)(at - mon) / 3 + 1 : 1;
    // Days since 1970, counting years from March so that the leap day comes last.
    long long yy = y - (mo <= 2), era = (yy >= 0 ? yy : yy - 399) / 400, yoe = yy - era * 400;
    long long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (time_t)((era * 146097 + doe - 719468) * 86400 + H * 3600 + M * 60 + S);
}

// Nobody else may swap what is in the staging folder, so it and "unsaved" in it must be real folders (not links) of ours
// that others cannot write to.
inline bool private_dir(const string &dir) {
    struct stat st;
    return !lstat(dir.c_str(), &st) && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022);
}
inline bool make_staging(string dir) {
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back(); // lstat("link/") would follow the link
    for (size_t at = 1; at != string::npos;) {
        at = dir.find('/', at);
        if (mkdir(dir.substr(0, at).c_str(), 0700) && errno != EEXIST && errno != EISDIR && errno != EROFS) return false;
        if (at != string::npos) at++;
    }
    string unsaved = dir + "/unsaved";
    struct stat st;
    return private_dir(dir) && !access(dir.c_str(), W_OK | X_OK) && (lstat(unsaved.c_str(), &st) ? errno == ENOENT : private_dir(unsaved));
}

// http://ADDRESS[:PORT][/], a numeric address
inline bool parse_address(string a, Options &o) {
    if (a.compare(0, 7, "http://")) return false;
    a = a.substr(7);
    if (!a.empty() && a.back() == '/') a.pop_back();
    size_t colon = a.find(':');
    long long port = 80;
    if (colon != string::npos && (!parse_number(a.substr(colon + 1), port) || port < 1 || port > 65535)) return false;
    struct in_addr ip;
    o.host = a.substr(0, colon), o.port = (int)port;
    return inet_pton(AF_INET, o.host.c_str(), &ip) == 1;
}
inline string default_staging() { // empty without a home folder. Not /tmp: others could get at it there
    const char *home = getenv("HOME");
    struct passwd *pw = home && *home ? nullptr : getpwuid(geteuid());
    string dir = home && *home ? home : pw && pw->pw_dir ? pw->pw_dir : "";
#ifdef __HAIKU__
    return dir.empty() ? dir : dir + "/config/cache/sfshare";
#else
    return dir.empty() ? dir : dir + "/.cache/sfshare";
#endif
}

/* ---- HTTP ---- */
struct Reply {
    int code = 0;
    bool close = false;
    long long length = -1;
    string etag, modified, range;
};
// Where a reply's body goes: a string or a file. begin() empties it, because a lost lookup is asked again.
struct Sink {
    string *mem = nullptr;
    int fd = -1;
    size_t limit = 256u << 20; // for mem
    off_t pos = 0;
    int begin() {
        pos = 0;
        if (mem) mem->clear();
        return fd >= 0 && ftruncate(fd, 0) ? fail(errno) : 0;
    }
    int put(const char *p, size_t n) {
        if (mem) {
            if (mem->size() + n > limit) return fail(EFBIG);
            mem->append(p, n);
        }
        while (fd >= 0 && n) {
            ssize_t w = pwrite(fd, p, n, pos);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return w ? fail(errno) : fail(EIO);
            p += w, n -= (size_t)w, pos += w;
        }
        return 0;
    }
};
struct Request {
    string method, path, headers; // path is not encoded; headers are whole lines
    string text;                  // a small body, or
    int body_fd = -1;             // a file of
    long long body_len = 0;       // this many bytes
    bool safe = false;            // changes nothing, so it can be repeated when the connection is lost
    bool bulk = false;            // moves file contents
};

class Http {
public:
    explicit Http(const Options &o) : opt(o) {}
    ~Http() { for (Conn *c : idle) drop(c); }

    // 0 once a complete reply is in; reply.code then says what the server thought.
    int run(const Request &rq, Reply &rp, Sink *sink) {
        string target = encode_path(rq.path);
        if (target.size() > 4000) return fail(ENAMETOOLONG);
        string head = rq.method + " " + target + " HTTP/1.1\r\nHost: " + opt.host + "\r\n" + rq.headers;
        long long len = rq.body_fd >= 0 ? rq.body_len : (long long)rq.text.size();
        if (len || rq.method == "PUT") head += "Content-Length: " + std::to_string(len) + "\r\n";
        if (rq.body_fd >= 0 && len) head += "Expect: 100-continue\r\n"; // be refused before sending, not halfway
        head += "\r\n" + rq.text;
        Slot slot(*this, rq.bulk);
        for (int tries = 0;; tries++) {
            Conn *c = nullptr;
            int r = rq.safe ? get(c, true) : proven(c);
            if (r) return r;
            rp = Reply();
            r = sink ? sink->begin() : 0;
            if (!r) r = talk(*c, rq, head, rp, sink);
            if (!r && !rp.close) put_back(c);
            else drop(c);
            if (r != fail(ECONNRESET) || !rq.safe || tries >= 3) return r;
            if (tries) usleep(50000 << tries); // the server is at its connection limit, perhaps
        }
    }

private:
    struct Conn { int fd = -1; size_t off = 0, len = 0; long long used = 0; char buf[65536]; };
    struct Slot { // at most 8 connections, 4 of them moving files, so lookups stay quick during big copies
        Http &h;
        bool bulk;
        Slot(Http &h, bool bulk) : h(h), bulk(bulk) {
            Lock l(h.mu);
            h.cv.wait(l, [&] { return h.busy < 8 && (!bulk || h.busy_bulk < 4); });
            h.busy++, h.busy_bulk += bulk;
        }
        ~Slot() {
            { Lock l(h.mu); h.busy--, h.busy_bulk -= bulk; }
            h.cv.notify_all();
        }
    };
    const Options &opt;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<Conn *> idle;
    int busy = 0, busy_bulk = 0;
    long long down_until = 0;
    int down_err = 0;

    static void drop(Conn *c) { if (c) close(c->fd), delete c; }
    void put_back(Conn *c) {
        c->used = now_ms();
        Lock l(mu);
        idle.push_back(c);
    }
    static int wait(int fd, int events, int ms) {
        long long end = now_ms() + ms;
        for (;;) {
            struct pollfd p = {fd, (short)events, 0};
            long long left = end - now_ms();
            int r = poll(&p, 1, left > 0 ? (int)left : 0);
            if (r > 0) return p.revents;
            if (!r) return fail(ETIMEDOUT);
            if (errno != EINTR) return fail(errno);
        }
    }
    int connect_new(Conn *&out) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return fail(errno);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET, a.sin_port = htons((unsigned short)opt.port);
        int err = 0;
        if (inet_pton(AF_INET, opt.host.c_str(), &a.sin_addr) != 1) err = EINVAL;
        else if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
            err = errno;
            if (err == EINPROGRESS || err == EINTR) {
                int r = wait(fd, POLLOUT, opt.connect_ms);
                socklen_t n = sizeof err;
                if (r < 0) err = r;
                else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n)) err = errno;
            }
        }
        Lock l(mu);
        if (err) {
            close(fd);
            down_until = now_ms() + opt.down_ms, down_err = fail(err);
            return down_err;
        }
        down_until = 0;
        out = new Conn;
        out->fd = fd;
        return 0;
    }
    int get(Conn *&out, bool quick) {
        {
            Lock l(mu);
            while (!idle.empty()) {
                Conn *c = idle.back();
                idle.pop_back();
                struct pollfd p = {c->fd, POLLIN, 0}; // anything to read on an idle connection is its end
                if (now_ms() - c->used < 20000 && !poll(&p, 1, 0)) { out = c; return 0; }
                drop(c);
            }
            if (quick && now_ms() < down_until) return down_err;
        }
        return connect_new(out);
    }
    // A change is sent once only, so first make sure that a worker is really listening on a new connection.
    int proven(Conn *&out) {
        for (int tries = 0;; tries++) {
            int r = get(out, false);
            if (r || out->used) return r;
            Request rq;
            rq.method = "OPTIONS";
            Reply rp;
            r = talk(*out, rq, "OPTIONS / HTTP/1.1\r\nHost: " + opt.host + "\r\n\r\n", rp, nullptr);
            if (!r && !rp.close) return 0;
            drop(out), out = nullptr;
            if ((r && r != fail(ECONNRESET)) || tries >= 4) return r ? r : fail(ECONNRESET); // a silent server is not asked twice
            usleep(50000 << tries);
        }
    }
    int send_all(Conn &c, const char *p, size_t n) {
        while (n) {
            ssize_t w = send(c.fd, p, n, MSG_NOSIGNAL);
            if (w > 0) { p += w, n -= (size_t)w; continue; }
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                int r = wait(c.fd, POLLOUT, opt.stall_ms);
                if (r < 0) return r;
                continue;
            }
            return fail(ECONNRESET);
        }
        return 0;
    }
    int fill(Conn &c) {
        for (;;) {
            ssize_t n = recv(c.fd, c.buf, sizeof c.buf, 0);
            if (n > 0) { c.off = 0, c.len = (size_t)n; return 0; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                int r = wait(c.fd, POLLIN, opt.stall_ms);
                if (r < 0) return r;
                continue;
            }
            return fail(ECONNRESET);
        }
    }
    int line(Conn &c, string &out) {
        out.clear();
        for (;;) {
            if (c.off == c.len) {
                int r = fill(c);
                if (r) return r;
            }
            char ch = c.buf[c.off++];
            if (ch == '\n') {
                if (!out.empty() && out.back() == '\r') out.pop_back();
                return 0;
            }
            if (out.size() > 8192) return fail(EPROTO);
            out += ch;
        }
    }
    int read_head(Conn &c, Reply &rp) {
        string l;
        int r = line(c, l);
        if (r) return r;
        rp = Reply();
        if (sscanf(l.c_str(), "HTTP/1.%*d %d", &rp.code) != 1) return fail(EPROTO);
        for (;;) {
            if ((r = line(c, l))) return r;
            if (l.empty()) return 0;
            size_t colon = l.find(':');
            if (colon == string::npos) return fail(EPROTO);
            string name = l.substr(0, colon), v = l.substr(std::min(l.size(), l.find_first_not_of(" \t", colon + 1)));
            if (!strcasecmp(name.c_str(), "Content-Length")) { if (!parse_number(v, rp.length)) return fail(EPROTO); }
            else if (!strcasecmp(name.c_str(), "Connection")) rp.close = !strcasecmp(v.c_str(), "close");
            else if (!strcasecmp(name.c_str(), "ETag")) rp.etag = v;
            else if (!strcasecmp(name.c_str(), "Last-Modified")) rp.modified = v;
            else if (!strcasecmp(name.c_str(), "Content-Range")) rp.range = v;
            else if (!strcasecmp(name.c_str(), "Transfer-Encoding")) return fail(EPROTO); // dav.c never does
        }
    }
    int send_file(Conn &c, const Request &rq, bool &answered) {
        std::vector<char> buf(256 << 10);
        for (long long at = 0; at < rq.body_len;) {
            if (opt.stop && *opt.stop) return fail(EINTR);
            ssize_t n = pread(rq.body_fd, buf.data(), (size_t)std::min<long long>((long long)buf.size(), rq.body_len - at), (off_t)at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n ? fail(errno) : fail(EIO); // closing now makes the server throw the part it has away
            struct pollfd p = {c.fd, POLLIN, 0};
            if (poll(&p, 1, 0) > 0) { answered = true; return 0; } // refused halfway, such as a full disk
            int r = send_all(c, buf.data(), (size_t)n);
            if (r == fail(ECONNRESET)) { answered = true; return 0; }   // the reason may still be readable
            if (r) return r;
            at += n;
        }
        return 0;
    }
    int talk(Conn &c, const Request &rq, const string &head, Reply &rp, Sink *sink) {
        int r = send_all(c, head.data(), head.size());
        if (!r) r = read_head(c, rp);
        if (r) return r;
        if (rp.code == 100) {
            bool cut = false;
            if ((r = send_file(c, rq, cut)) || (r = read_head(c, rp))) return r;
            if (cut) {
                rp.close = true;
                if (rp.code < 400) return fail(EPROTO); // it cannot have liked a file it did not get
            }
        } else if (rq.body_fd >= 0 && rq.body_len) {
            rp.close = true;
            if (rp.code < 400) return fail(EPROTO);
        }
        if (rp.code == 204 || rp.code == 304) return 0;
        if (rp.length < 0) return fail(EPROTO);
        for (long long left = rp.length; left;) {
            if (opt.stop && *opt.stop) return fail(EINTR);
            if (c.off == c.len && (r = fill(c))) return r;
            size_t n = (size_t)std::min<long long>(left, (long long)(c.len - c.off));
            // An error page must not land in the caller's file.
            if (sink && rp.code < 300 && (r = sink->put(c.buf + c.off, n))) return r;
            c.off += n, left -= (long long)n;
        }
        return 0;
    }
};

/* ---- the shared folder ---- */
struct Attr {
    bool dir = false, readonly = false;
    long long size = 0;
    time_t mtime = 0, ctime = 0;
    string etag, label;
};
typedef std::vector<std::pair<string, Attr>> Listing;

struct Node { // one open file, shared by all its handles
    std::mutex io; // held across network traffic; everything below "guarded by io" needs it
    int fd = -1;            // guarded by io: the local copy, once the file is being written
    bool failed = false;    // guarded by io: the last upload failed and nothing was written since
    long long next = 0;     // guarded by io: where a sequential reader would go on
    size_t window = 0;      // guarded by io
    string path;            // the rest is guarded by Share::mu
    Attr attr;              // its etag is the version that a save may replace
    long long checked = 0;
    int opens = 0;
    bool staged = false, dirty = false;
    bool gone = false;      // deleted here: what is written to it now goes nowhere
    bool replaced = false;  // and gone, but by somebody else's doing: saving it is an error
    ~Node() { if (fd >= 0) close(fd); }
};
typedef std::shared_ptr<Node> NodeRef;
struct Handle { NodeRef node; std::atomic<bool> append; };

class Share {
public:
    static const size_t BLOCK = 64 << 10, WINDOW = 2 << 20;

    explicit Share(const Options &o) : opt(o), http(opt) {}
    const Options &options() const { return opt; }

    int getattr(const string &path, Attr &a) {
        {
            Lock l(mu);
            auto n = nodes.find(path);
            if (n != nodes.end() && n->second->dirty) { a = n->second->attr; return 0; }
            auto c = attrs.find(path);
            if (c != attrs.end() && now_ms() - c->second.second < opt.attr_ms) { a = c->second.first; return 0; }
        }
        return stat_now(path, a);
    }

    void getattr(Node &n, Attr &a) { Lock l(mu); a = n.attr; } // of an open file, also when its name is gone

    int list(const string &path, Listing &out) {
        Attr self;
        int r = propfind(path, 1, self, &out);
        if (r) return r;
        return self.dir ? 0 : fail(ENOTDIR);
    }

    int open(const string &path, int flags, Handle *&out) {
        Claim c(*this, {path});
        return open_claimed(path, flags, out);
    }

    // The empty file is made on the Mac right away: its name is taken, and a refusal is heard before any writing.
    // `made` tells whether it is new, or was there already and has been opened.
    int create(const string &path, int flags, Handle *&out, bool *made = nullptr) {
        if (made) *made = false;
        if (reserved(path)) return fail(EACCES);
        Claim c(*this, {path});
        Request rq = change("PUT", path);
        rq.headers = "If-None-Match: *\r\n";
        Reply rp;
        int r = http.run(rq, rp, nullptr);
        forget(path, false);
        if (!r) r = put_error(rp.code, path);
        if (r == fail(EEXIST) && !(flags & O_EXCL)) return open_claimed(path, flags, out); // it appeared since the kernel looked
        if (r) return r;
        NodeRef n = std::make_shared<Node>();
        Lock io(n->io);
        if ((r = stage(*n, false))) return r;
        Lock l(mu);
        n->path = path, n->opens = 1;
        NodeRef &at = nodes[path];
        if (at) at->gone = at->replaced = true; // still open here, but deleted on the Mac: it must not get mixed up with this one
        at = n;
        took(*n, rp, 0);
        out = new Handle{n, (flags & O_APPEND) != 0};
        if (made) *made = true;
        return 0;
    }

    ssize_t read(Handle &h, char *buf, size_t len, off_t off) {
        Node &n = *h.node;
        Lock io(n.io);
        int r = refresh(n, false);
        if (r && !n.staged) return r;
        if (n.staged) {
            size_t got = 0;
            while (got < len) {
                ssize_t k = pread(n.fd, buf + got, len - got, off + (off_t)got);
                if (k < 0 && errno == EINTR) continue;
                if (k < 0) return fail(errno);
                if (!k) break;
                got += (size_t)k;
            }
            return (ssize_t)got;
        }
        for (int tries = 0; tries < 4; tries++) {
            ssize_t k = read_remote(n, buf, len, off);
            if (k != fail(ESTALE)) return k;
            if ((r = refresh(n, true))) return r; // changed on the Mac in the middle: read the new file from the start
        }
        return fail(EIO);
    }

    ssize_t write(Handle &h, const char *buf, size_t len, off_t off) {
        Node &n = *h.node;
        Lock io(n.io);
        int r = stage(n, true);
        if (r) return r;
        if (h.append) { Lock l(mu); off = (off_t)n.attr.size; }
        size_t done = 0;
        while (done < len) {
            ssize_t k = pwrite(n.fd, buf + done, len - done, off + (off_t)done);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) { r = k ? fail(errno) : fail(EIO); break; }
            done += (size_t)k;
        }
        if (done) {
            Lock l(mu);
            n.attr.size = std::max<long long>(n.attr.size, (long long)off + (long long)done);
            n.attr.mtime = time(nullptr), n.dirty = true, n.failed = false;
        }
        return done ? (ssize_t)done : r;
    }

    int truncate(Handle &h, off_t size) { return truncate(*h.node, size); }
    int truncate(Node &n, off_t size) {
        Lock io(n.io);
        return resize(n, size);
    }
    // By name there is no close to wait for, so the result is uploaded before this returns.
    int truncate(const string &path, off_t size) {
        Handle *h = nullptr;
        int r = open(path, O_WRONLY, h);
        if (r) return r;
        r = truncate_now(*h, size);
        release(h);
        return r;
    }
    int truncate_now(Handle &h, off_t size) {
        Node &n = *h.node;
        Lock io(n.io);
        bool was;
        { Lock l(mu); was = n.dirty; }
        int r = resize(n, size);
        if (!r) r = upload(n);
        if (r && !was) unstage(n); // the caller was told it failed, so it must not happen later after all
        return r;
    }

    // Called for every close() and for fsync(): the only place where a program can hear that an upload failed.
    int flush(Handle &h) { return flush(*h.node); }
    int flush(Node &n) {
        Lock io(n.io);
        return upload(n);
    }
    void release(Handle *h) {
        leave(h->node);
        delete h;
    }

    int mkdir(const string &path) {
        if (reserved(path)) return fail(EACCES);
        Claim c(*this, {path});
        int code, r = simple(change("MKCOL", path), code);
        forget(path, false);
        if (r) return r;
        if (code == 201) return 0;
        if (code == 405) return fail(EEXIST);
        return code == 409 ? fail(ENOENT) : code == 404 ? fail(EACCES) : status_error(code, path);
    }

    int unlink(const string &path) {
        Claim c(*this, {path});
        std::vector<NodeRef> open_nodes;
        std::vector<Lock> held;
        lock_under({path}, open_nodes, held);
        Attr a;
        int r = stat_now(path, a); // never from the cache: DELETE would remove a folder and everything in it
        if (r) return r;
        return a.dir ? fail(EISDIR) : remove(path, open_nodes);
    }
    int rmdir(const string &path) {
        if (path == "/") return fail(EBUSY);
        Claim c(*this, {path});
        int r = must_be_empty(path);
        return r ? r : remove(path, {});
    }

    int rename(const string &from, const string &to) {
        if (from == to) return 0;
        if (reserved(from) || reserved(to)) return fail(EACCES);
        if (under(to, from)) return fail(EINVAL);
        Claim c(*this, {from, to});
        std::vector<NodeRef> open_nodes;
        std::vector<Lock> held;
        lock_under({from, to}, open_nodes, held);
        Request rq = change("MOVE", from);
        string dest = encode_path(to);
        if (dest.size() > 4000) return fail(ENAMETOOLONG);
        dest = "Destination: http://" + opt.host + dest + "\r\n";
        rq.headers = dest + "Overwrite: F\r\n";
        bool same = false;
        int code, r = simple(rq, code);
        if (!r && code == 412) { // something is there
            Attr a, b;
            if ((r = stat_now(from, a)) || (r = stat_now(to, b))) return r;
            // Two names of one file: a link and what it points to, or on a Mac disk two spellings of one name. The server
            // renames in place for the second kind only; for the others it would delete the file itself.
            if ((same = file_id(a) == file_id(b))) {
                if (parent_of(from) != parent_of(to)) return fail(EEXIST);
                Listing all;
                if ((r = list(parent_of(from), all))) return r;
                if (std::count_if(all.begin(), all.end(), [&](const Listing::value_type &k) { return file_id(k.second) == file_id(a); }) != 1)
                    return fail(EEXIST);
            } else {
                if (a.dir && !b.dir) return fail(ENOTDIR);
                if (!a.dir && b.dir) return fail(EISDIR);
                if (b.dir && (r = must_be_empty(to))) return r;
            }
            rq.headers = dest + "Overwrite: T\r\n";
            r = simple(rq, code);
        }
        forget(from, true), forget(to, true);
        if (r) return r;
        if (code == 409) return fail(ENOENT);
        if (code == 403 && first_part(from) != first_part(to) && from.find('/', 1) != string::npos &&
            to.find('/', 1) != string::npos && several())
            return fail(EXDEV); // two shared folders: the server only moves inside one, and mv then copies
        if (code != 201 && code != 204) return status_error(code, from);
        Lock l(mu);
        for (auto &n : open_nodes)
            if (under(n->path, to)) n->gone = true, n->replaced = same, erase(*n);
        for (auto &n : open_nodes)
            if (!n->gone && n->opens && under(n->path, from)) {
                erase(*n);
                n->path = to + n->path.substr(from.size());
                nodes[n->path] = n;
            }
        return 0;
    }

private:
    typedef std::pair<string, string> Block; // key, bytes
    const Options opt;
    Http http;
    std::mutex mu; // tables and the Node fields that say so; never held across network traffic
    std::multiset<string> claims;
    std::condition_variable unclaimed;
    std::map<string, NodeRef> nodes;
    std::map<string, std::pair<Attr, long long>> attrs;
    unsigned long long generation = 0; // counts our own changes, so a lookup that raced with one is not kept
    std::list<Block> lru;
    std::unordered_map<string, std::list<Block>::iterator> blocks;

    static Request change(const char *method, const string &path) {
        Request rq;
        rq.method = method, rq.path = path;
        return rq;
    }
    int simple(const Request &rq, int &code) {
        Reply rp;
        int r = http.run(rq, rp, nullptr);
        code = rp.code;
        return r;
    }
    // The server keeps /_drop and /_out for drag and drop; they would hide shared folders of those names anyway.
    static bool reserved(const string &path) {
        string f = first_part(path);
        return !strcasecmp(f.c_str(), "_drop") || !strcasecmp(f.c_str(), "_out");
    }
    static int status_error(int code, const string &path) {
        switch (code) {
        case 400: return path.size() > 900 || leaf_of(path).size() > 200 ? fail(ENAMETOOLONG) : fail(EINVAL);
        case 403: return fail(EACCES);
        case 404: return fail(ENOENT);
        case 405: return fail(EISDIR);
        case 409: return fail(ENOTEMPTY);
        case 412: return fail(ESTALE);
        case 413: return fail(EFBIG);
        case 501: return fail(ENOSYS);
        case 507: return fail(ENOSPC);
        default: return fail(EIO);
        }
    }
    static int put_error(int code, const string &path) {
        if (code == 201 || code == 204) return 0;
        if (code == 409) return fail(ENOENT); // no such parent folder
        if (code == 412) return fail(EEXIST);
        if (code == 404) return fail(EACCES); // the top level of several shared folders, or nothing is shared
        return status_error(code, path);
    }

    /* lookups */
    static bool tag(const string &x, size_t from, size_t to, const char *name, string &out) {
        string open = string("<") + name + ">", shut = string("</") + name + ">";
        size_t a = x.find(open, from);
        if (a == string::npos || a >= to) return false;
        a += open.size();
        size_t b = x.find(shut, a);
        if (b == string::npos || b > to) return false;
        out = unescape_xml(x.substr(a, b - a));
        return true;
    }
    int propfind(const string &path, int depth, Attr &self, Listing *kids) {
        if (reserved(path)) return fail(ENOENT);
        Request rq = change("PROPFIND", path);
        rq.safe = true;
        rq.headers = depth ? "Depth: 1\r\n" : "Depth: 0\r\n";
        rq.text = "<D:propfind xmlns:D=\"DAV:\" xmlns:M=\"urn:schemas-microsoft-com:\"><D:prop><D:displayname/><D:resourcetype/>"
                  "<D:getcontentlength/><D:getlastmodified/><D:creationdate/><D:getetag/><M:Win32CreationTime/>"
                  "<M:Win32FileAttributes/></D:prop></D:propfind>";
        unsigned long long gen;
        { Lock l(mu); gen = generation; }
        string x;
        Sink sink;
        sink.mem = &x;
        Reply rp;
        int r = http.run(rq, rp, &sink);
        if (r) return r;
        if (rp.code != 207) return rp.code < 400 ? fail(EPROTO) : status_error(rp.code, path);
        if (x.find("</D:multistatus>") == string::npos) return fail(EPROTO);
        static const char open[] = "<D:response>", shut[] = "</D:response>";
        bool first = true;
        Listing found;
        for (size_t a = 0; (a = x.find(open, a)) != string::npos; first = false) {
            size_t b = x.find(shut, a);
            if (b == string::npos) return fail(EPROTO);
            const string one = x.substr(a, b - a); // searching x for what this one lacks would go through all the others
            const size_t end = one.size();
            string href, v, name;
            Attr t;
            if (!tag(one, 0, end, "D:href", href) || !decode(href, name) || !tag(one, 0, end, "D:getetag", t.etag)) return fail(EPROTO);
            t.dir = one.find("<D:collection/>") != string::npos;
            if (!tag(one, 0, end, "D:getcontentlength", v) || !parse_number(v, t.size)) return fail(EPROTO);
            if (tag(one, 0, end, "D:getlastmodified", v)) t.mtime = t.ctime = parse_date(v);
            if (tag(one, 0, end, "M:Win32CreationTime", v)) t.ctime = parse_date(v);
            if (tag(one, 0, end, "M:Win32FileAttributes", v)) t.readonly = strtoul(v.c_str(), nullptr, 16) & 1;
            tag(one, 0, end, "D:displayname", t.label); // for people: the server leaves control characters out of it
            a = b;
            if (first) { self = t; continue; }      // the server always starts with the folder itself
            while (name.size() > 1 && name.back() == '/') name.pop_back();
            name = leaf_of(name);
            if (name.empty() || name == "." || name == "..") return fail(EPROTO); // not skipped: the folder might pass for empty
            if (path == "/" && reserved("/" + name)) continue;
            found.emplace_back(name, t);
        }
        if (first) return fail(EPROTO);
        Lock l(mu);
        if (gen == generation) {
            long long t = now_ms();
            if (attrs.size() > 100000) attrs.clear();
            attrs[path] = {self, t};
            for (auto &k : found) attrs[join(path, k.first)] = {k.second, t};
        }
        if (kids) kids->swap(found);
        return 0;
    }
    // For what the server is about to delete with everything in it. It leaves names out of a listing when the whole path
    // gets too long for it (1024 bytes on the Mac, 4096 encoded), so far down "empty" cannot be trusted.
    int must_be_empty(const string &path) {
        if (path.size() > 700) return fail(ENAMETOOLONG);
        Listing kids;
        int r = list(path, kids);
        return r ? r : kids.empty() ? 0 : fail(ENOTEMPTY);
    }
    static string file_id(const Attr &a) { return a.etag.substr(0, a.etag.find('-')); } // the server's ETag begins with the inode
    int stat_now(const string &path, Attr &a) { return propfind(path, 0, a, nullptr); }
    void forget(const string &path, bool below) {
        Lock l(mu);
        generation++;
        attrs.erase(path), attrs.erase(parent_of(path));
        if (!below) return;
        string top = path + "/";
        auto a = attrs.lower_bound(top), b = a;
        while (b != attrs.end() && !b->first.compare(0, top.size(), top)) ++b;
        attrs.erase(a, b);
    }
    bool several() { // folders are shared under a made-up top level, which alone has no name
        Attr a;
        return !stat_now("/", a) && a.label.empty();
    }

    /* open files. Lock order: Claim, Node::io (several: by address), then mu. */

    // Whoever makes, opens, renames or deletes a name claims it, with everything below and above it, until done. So no
    // file is opened or made under a name that is just being changed. Upper and lower case may be one file on a Mac.
    struct Claim {
        Share &s;
        const std::vector<string> paths;
        Claim(Share &s, std::vector<string> p) : s(s), paths(std::move(p)) {
            Lock l(s.mu);
            s.unclaimed.wait(l, [&] {
                for (auto &c : s.claims)
                    for (auto &p : paths)
                        if (overlap(c, p)) return false;
                return true;
            });
            s.claims.insert(paths.begin(), paths.end());
        }
        ~Claim() {
            {
                Lock l(s.mu);
                for (auto &p : paths) s.claims.erase(s.claims.find(p));
            }
            s.unclaimed.notify_all();
        }
        static bool overlap(const string &a, const string &b) {
            const string &top = a.size() < b.size() ? a : b, &p = a.size() < b.size() ? b : a;
            return !strncasecmp(p.c_str(), top.c_str(), top.size()) && (p.size() == top.size() || p[top.size()] == '/');
        }
    };
    int open_claimed(const string &path, int flags, Handle *&out) {
        Attr a;
        bool writing = (flags & O_ACCMODE) != O_RDONLY;
        int r = stat_now(path, a);
        if (r) return r;
        if (a.dir) return fail(EISDIR);
        if (writing && a.readonly) return fail(EACCES); // the server would replace even a read-only file
        NodeRef n = enter(path);
        {
            Lock io(n->io);
            adopt(*n, a);
            if (writing && (flags & O_TRUNC)) r = resize(*n, 0);
        }
        if (r) { leave(n); return r; }
        out = new Handle{n, writing && (flags & O_APPEND)};
        return 0;
    }
    NodeRef enter(const string &path) {
        Lock l(mu);
        NodeRef &n = nodes[path];
        if (!n) n = std::make_shared<Node>(), n->path = path;
        n->opens++;
        return n;
    }
    void erase(Node &n) { // with mu
        auto at = nodes.find(n.path);
        if (at != nodes.end() && at->second.get() == &n) nodes.erase(at);
    }
    void leave(const NodeRef &n) {
        Lock io(n->io);
        bool last;
        { Lock l(mu); last = n->opens == 1 && n->dirty && (!n->gone || n->replaced); }
        // close() normally uploaded already. If that failed, the program knows: keep the data here and do not try behind
        // its back.
        if (last && (n->failed || upload(*n))) rescue(*n), unstage(*n);
        Lock l(mu);
        if (!--n->opens) erase(*n);
    }
    void lock_under(const std::vector<string> &tops, std::vector<NodeRef> &found, std::vector<Lock> &held) {
        {
            Lock l(mu);
            for (auto &n : nodes)
                for (auto &t : tops)
                    if (under(n.first, t)) { found.push_back(n.second); break; }
        }
        std::sort(found.begin(), found.end());
        for (auto &n : found) held.emplace_back(n->io);
    }
    int remove(const string &path, const std::vector<NodeRef> &open_nodes) {
        int code, r = simple(change("DELETE", path), code);
        forget(path, true);
        if (r) return r;
        if (code != 204) return status_error(code, path);
        Lock l(mu);
        for (auto &n : open_nodes) n->gone = true, erase(*n);
        return 0;
    }

    /* the functions below need n.io */
    void unstage(Node &n) {
        if (n.fd >= 0) close(n.fd);
        n.fd = -1, n.failed = false;
        Lock l(mu);
        n.staged = n.dirty = false, n.checked = 0;
    }
    void adopt(Node &n, const Attr &a) { // fresh from the server; local changes win over it
        bool stale;
        {
            Lock l(mu);
            n.checked = now_ms();
            if (n.dirty || n.gone) return;
            stale = n.staged && a.etag != n.attr.etag;
            n.attr = a;
        }
        if (stale) unstage(n);
    }
    int refresh(Node &n, bool force) {
        string path;
        {
            Lock l(mu);
            if (n.dirty || (n.gone && n.staged)) return 0;
            if (n.gone) return fail(ESTALE);
            if (!force && now_ms() - n.checked < opt.attr_ms) return 0;
            path = n.path;
        }
        Attr a;
        int r = stat_now(path, a);
        if (!r && a.dir) r = fail(ESTALE);
        if (!r) adopt(n, a);
        return r;
    }
    int temp_file(int &out) {
        string name = opt.staging + "/stage-XXXXXX";
        int fd = mkstemp(&name[0]);
        if (fd < 0) return errno == ENOSPC ? fail(ENOSPC) : fail(EIO); // "no such file" would point at the wrong one
        ::unlink(name.c_str()); // it goes away by itself, even after a crash
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        out = fd;
        return 0;
    }
    // Give the file a local copy to edit: with the server's contents, or empty.
    int stage(Node &n, bool keep) {
        if (n.fd >= 0) return 0;
        int fd = -1, r = 0;
        for (int tries = 0;; tries++) {
            Attr a;
            string path;
            bool gone;
            { Lock l(mu); a = n.attr, path = n.path, gone = n.gone; }
            if (keep && a.size && gone) return fail(ESTALE);
            if ((r = temp_file(fd))) return r;
            if (!keep || !a.size) break;
            Request rq = change("GET", path);
            rq.safe = rq.bulk = true;
            rq.headers = "If-Match: " + a.etag + "\r\n";
            Sink sink;
            sink.fd = fd;
            Reply rp;
            r = http.run(rq, rp, &sink);
            if (!r && rp.code == 200) r = sink.pos == a.size ? 0 : fail(EIO);
            else if (!r) r = rp.code < 400 ? fail(EPROTO) : status_error(rp.code, path);
            if (!r) break;
            close(fd);
            if (r != fail(ESTALE) || tries >= 3) return r;
            if ((r = refresh(n, true))) return r;
        }
        n.fd = fd;
        Lock l(mu);
        n.staged = true;
        if (!keep) n.attr.size = 0;
        return 0;
    }
    int resize(Node &n, off_t size) {
        if (size < 0) return fail(EINVAL);
        int r = refresh(n, false); // the version there now is the one meant
        {
            Lock l(mu);
            if (r && !n.gone) return r;
            if (size == n.attr.size) return 0;
        }
        if ((r = stage(n, size > 0))) return r;
        if (ftruncate(n.fd, size)) return fail(errno);
        n.failed = false;
        Lock l(mu);
        n.attr.size = size, n.attr.mtime = time(nullptr), n.dirty = true;
        return 0;
    }
    void took(Node &n, const Reply &rp, long long size) { // with mu: the server has the file as it is here
        n.attr.size = size, n.attr.etag = rp.etag;
        n.attr.mtime = parse_date(rp.modified);
        if (!n.attr.ctime) n.attr.ctime = n.attr.mtime;
        n.dirty = n.failed = false, n.checked = now_ms();
        attrs[n.path] = {n.attr, n.checked};
    }
    int upload(Node &n) {
        Request rq;
        {
            Lock l(mu);
            if (n.gone && !n.replaced) n.dirty = false; // deleted meanwhile: there is nothing to save it as
            if (!n.dirty) return 0;
            if (n.gone) { n.failed = true; return fail(ESTALE); }
            rq = change("PUT", n.path);
            // Always, also for a file written anew. An empty header would count as none; "" matches nothing.
            rq.headers = "If-Match: " + (n.attr.etag.empty() ? "\"\"" : n.attr.etag) + "\r\n";
        }
        struct stat st;
        if (fstat(n.fd, &st)) return fail(errno);
        rq.bulk = true, rq.body_fd = n.fd, rq.body_len = st.st_size;
        Reply rp;
        int r = http.run(rq, rp, nullptr);
        forget(rq.path, false);
        if (!r) r = put_error(rp.code, rq.path);
        if (r == fail(EEXIST)) r = fail(ESTALE); // If-Match: somebody changed it on the Mac since we read it
        if (r) {
            n.failed = true;
            return r;
        }
        Lock l(mu);
        took(n, rp, st.st_size);
        return 0;
    }
    // Haiku's kernel does not hand the result of closing a file to the program, so tell the person instead.
    static void tell(const string &text) {
#ifdef __HAIKU__
        const char *argv[] = {"notify", "--type", "error", "--group", "Mac folders", "--title", "File not saved", text.c_str(), nullptr};
        pid_t pid;
        if (!posix_spawn(&pid, "/bin/notify", nullptr, nullptr, (char **)argv, environ))
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
#else
        (void)text;
#endif
    }
    void rescue(Node &n) {
        string path;
        { Lock l(mu); path = n.path; }
        struct stat st;
        if (n.fd < 0 || fstat(n.fd, &st) || !st.st_size) return;
        string dir = opt.staging + "/unsaved", leaf = leaf_of(path);
        ::mkdir(dir.c_str(), 0700);
        int out = -1;
        string name;
        for (int i = 0; i < 1000 && out < 0; i++) {
            name = dir + "/" + std::to_string((long long)time(nullptr)) + "-" + std::to_string(i) + "-" + leaf.substr(0, 200);
            out = ::open(name.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (out < 0 && errno != EEXIST) break;
        }
        Sink sink;
        sink.fd = out;
        bool ok = out >= 0;
        std::vector<char> buf(256 << 10);
        for (off_t at = 0; ok && at < st.st_size;) {
            ssize_t k = pread(n.fd, buf.data(), buf.size(), at);
            if (k < 0 && errno == EINTR) continue;
            ok = k > 0 && !sink.put(buf.data(), (size_t)k);
            at += k;
        }
        if (out >= 0 && close(out)) ok = false;
        tell(ok ? "Could not save \"" + leaf + "\" on the Mac. Your version is in " + name
                : "Could not save \"" + leaf + "\" on the Mac, and could not keep a copy.");
        if (ok) syslog(LOG_ERR, "sfshare: could not save %s on the Mac; its contents are in %s", path.c_str(), name.c_str());
        else syslog(LOG_ERR, "sfshare: could not save %s on the Mac, nor keep a copy in %s", path.c_str(), dir.c_str());
    }

    /* reading, through a cache of blocks that belong to one version (ETag) of a file */
    ssize_t read_remote(Node &n, char *buf, size_t len, off_t off) {
        Attr a;
        string path;
        { Lock l(mu); a = n.attr, path = n.path; }
        if (off >= a.size) return 0;
        len = (size_t)std::min<long long>((long long)len, a.size - off);
        // The kernel may send a few reads of one reader at once and out of order.
        bool onward = off + (long long)(4 * BLOCK) >= n.next && off <= n.next + (long long)(4 * BLOCK);
        if (!onward) n.window = 0;
        string prefix = path + '\n' + a.etag + '\n';
        for (size_t got = 0; got < len;) {
            long long at = off + (long long)got, index = at / (long long)BLOCK;
            size_t skip = (size_t)(at % (long long)BLOCK), k;
            if (!(k = cached(prefix, index, skip, buf + got, len - got))) {
                n.window = std::min(WINDOW + 0, std::max(n.window * 2, BLOCK + 0));
                long long from = index * (long long)BLOCK;
                long long need = (off + (long long)len + (long long)BLOCK - 1) / (long long)BLOCK * (long long)BLOCK; // whole blocks only
                long long to = std::min<long long>(a.size, std::max<long long>(from + (long long)n.window, need));
                string data;
                int r = fetch(path, a, from, to, data);
                if (r) return r;
                k = std::min(len - got, data.size() - skip);
                memcpy(buf + got, data.data() + skip, k);
                keep(prefix, index, data);
            }
            got += k;
        }
        n.next = off + (long long)len;
        return (ssize_t)len;
    }
    int fetch(const string &path, const Attr &a, long long from, long long to, string &data) {
        Request rq = change("GET", path);
        rq.safe = rq.bulk = true;
        string range = std::to_string(from) + "-" + std::to_string(to - 1);
        rq.headers = "Range: bytes=" + range + "\r\nIf-Match: " + a.etag + "\r\n";
        Sink sink;
        sink.mem = &data;
        Reply rp;
        int r = http.run(rq, rp, &sink);
        if (r) return r;
        if (rp.code == 412 || rp.code == 416) return fail(ESTALE);
        if (rp.code >= 400) return status_error(rp.code, path);
        if (rp.code != 206 || rp.range.compare(0, 7 + range.size(), "bytes " + range + "/") || (long long)data.size() != to - from)
            return fail(EPROTO);
        return 0;
    }
    size_t cached(const string &prefix, long long index, size_t skip, char *out, size_t len) {
        Lock l(mu);
        auto at = blocks.find(prefix + std::to_string(index));
        if (at == blocks.end()) return 0;
        lru.splice(lru.begin(), lru, at->second);
        const string &b = at->second->second;
        size_t k = skip < b.size() ? std::min(len, b.size() - skip) : 0;
        memcpy(out, b.data() + skip, k);
        return k;
    }
    void keep(const string &prefix, long long index, const string &data) {
        Lock l(mu);
        for (size_t at = 0; at < data.size(); at += BLOCK, index++) {
            string key = prefix + std::to_string(index);
            if (blocks.count(key)) continue;
            lru.emplace_front(key, data.substr(at, BLOCK));
            blocks[key] = lru.begin();
        }
        while (lru.size() > opt.cache_blocks) blocks.erase(lru.back().first), lru.pop_back();
    }
};

} // namespace sf
