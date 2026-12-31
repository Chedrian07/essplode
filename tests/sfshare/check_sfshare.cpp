// SPDX-License-Identifier: GPL-3.0-only
// The shared-folder client for Haiku (tools/haiku/sfshare_dav.h) against the real server, src/dav.c, on 127.0.0.1.
// A proxy between them cuts, stalls and refuses connections. Run by tests/sfshare/check.sh; needs neither FUSE nor Haiku.
#include "../../tools/haiku/sfshare_dav.h"
extern "C" {
#include "../../src/dav.h"
}
#include <atomic>
#include <fstream>
#include <random>
#include <signal.h>
#include <sstream>
#include <thread>

#ifndef POLLRDHUP
#define POLLRDHUP 0 // Linux only; elsewhere a closed connection shows as POLLHUP, which poll always reports
#endif

static int checks, failures;
#define CHECK(x) (checks++, (x) ? (void)0 : (void)(failures++, printf("FAIL line %d: %s\n", __LINE__, #x)))
static void eq(int line, const char *what, long long a, long long b) {
    checks++;
    if (a != b) failures++, printf("FAIL line %d: %s is %lld, not %lld\n", line, what, a, b);
}
#define EQ(a, b) eq(__LINE__, #a, (long long)(a), (long long)(b))

using std::string;
static string base, root;

/* ---- the server and the proxy ---- */
static int listen_on(int &port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 64) || getsockname(s, (struct sockaddr *)&a, &n)) abort();
    port = ntohs(a.sin_port);
    return s;
}
static int quick(int fd) { // no waiting to fill packets: the many small exchanges here would take 40 ms each
    int one = 1;
    if (fd >= 0) setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}
static int serve(string spec) {
    int port, s = listen_on(port);
    std::thread([=] { for (int fd; (fd = quick(accept(s, nullptr, nullptr))) >= 0;) dav_start(fd, spec.c_str()); }).detach();
    return port;
}
struct Faults {
    std::atomic<long long> cut_up{-1}, cut_down{-1}; // close after this many more bytes
    std::atomic<int> refuse{0};                      // close this many new connections at once
    std::atomic<bool> stall{false};                  // pass nothing on
    std::mutex mu;
    string lose_reply;                               // carry out one request of this method, but lose the answer
    std::map<string, int> count;                     // requests seen, by method
    int connections = 0;
    int n(const char *m) { std::lock_guard<std::mutex> l(mu); return count[m]; }
    void lose(const char *m) { std::lock_guard<std::mutex> l(mu); lose_reply = m; }
    // Hold back one request with this text in it (or, with reply, carry it out and hold back the answer) until let_go().
    string hold_text;
    bool hold_reply = false;
    std::atomic<bool> held{false};
    void hold(const string &text, bool reply = false) { std::lock_guard<std::mutex> l(mu); hold_text = text, hold_reply = reply; }
    bool wait_held() { for (int i = 0; i < 300 && !held; i++) usleep(1000); return held; }
    void let_go() { std::lock_guard<std::mutex> l(mu); hold_text.clear(), held = false; }
} faults;
static void relay(int a, int port) {
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET, to.sin_addr.s_addr = htonl(INADDR_LOOPBACK), to.sin_port = htons((unsigned short)port);
    int b = quick(socket(AF_INET, SOCK_STREAM, 0));
    if (connect(b, (struct sockaddr *)&to, sizeof to)) abort();
    std::vector<char> buf(65536);
    bool losing = false, holding = false;
    for (;;) {
        if (faults.stall) { usleep(10000); struct pollfd p = {a, POLLRDHUP, 0}; if (poll(&p, 1, 0) > 0) break; continue; }
        struct pollfd p[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
        if (poll(p, 2, 50) <= 0) continue;
        if (p[0].revents) {
            ssize_t n = recv(a, buf.data(), buf.size(), 0);
            if (n <= 0) break;
            string head(buf.data(), std::min<size_t>((size_t)n, 9));
            for (const char *m : {"OPTIONS", "PROPFIND", "GET", "PUT", "DELETE", "MKCOL", "MOVE"})
                if (!head.compare(0, strlen(m) + 1, string(m) + " ")) {
                    std::lock_guard<std::mutex> l(faults.mu);
                    faults.count[m]++;
                    if (faults.lose_reply == m) losing = true, faults.lose_reply.clear();
                }
            {
                std::lock_guard<std::mutex> l(faults.mu);
                if (!faults.hold_text.empty() && string(buf.data(), (size_t)n).find(faults.hold_text) != string::npos)
                    faults.hold_text.clear(), faults.held = holding = true;
            }
            if (holding && !faults.hold_reply) { while (faults.held) usleep(1000); holding = false; }
            if (faults.cut_up >= 0 && (faults.cut_up -= n) < 0) { faults.cut_up = -1; break; }
            send(b, buf.data(), (size_t)n, MSG_NOSIGNAL);
        }
        if (p[1].revents) {
            ssize_t n = recv(b, buf.data(), buf.size(), 0);
            if (n <= 0) break;
            if (holding) { while (faults.held) usleep(1000); holding = false; }
            if (losing && string(buf.data(), 12) != "HTTP/1.1 100") break;
            if (faults.cut_down >= 0 && (faults.cut_down -= n) < 0) { faults.cut_down = -1; break; }
            send(a, buf.data(), (size_t)n, MSG_NOSIGNAL);
        }
    }
    close(a), close(b);
}
static int proxy(int to) {
    int port, s = listen_on(port);
    std::thread([=] {
        for (int fd; (fd = quick(accept(s, nullptr, nullptr))) >= 0;) {
            { std::lock_guard<std::mutex> l(faults.mu); faults.connections++; }
            if (faults.refuse > 0) { faults.refuse--, close(fd); continue; }
            std::thread(relay, fd, to).detach();
        }
    }).detach();
    return port;
}

// A made-up server, for what the real one does only on a Mac disk or never. answer() gets the request's head.
static int fake(std::function<string(const string &)> answer) {
    int port, s = listen_on(port);
    std::thread([=] {
        for (int fd; (fd = quick(accept(s, nullptr, nullptr))) >= 0;)
            std::thread([=] {
                string in;
                char buf[4096];
                for (ssize_t n; (n = recv(fd, buf, sizeof buf, 0)) > 0;) {
                    in.append(buf, (size_t)n);
                    for (size_t end; (end = in.find("\r\n\r\n")) != string::npos;) {
                        size_t at = in.find("Content-Length: "), body = at < end ? (size_t)atoll(in.c_str() + at + 16) : 0;
                        if (in.size() < end + 4 + body) break;
                        string out = answer(in.substr(0, end + 2));
                        in.erase(0, end + 4 + body);
                        send(fd, out.data(), out.size(), MSG_NOSIGNAL);
                    }
                }
                close(fd);
            }).detach();
    }).detach();
    return port;
}
static string reply(const char *status, const string &body = "") {
    return string("HTTP/1.1 ") + status + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
static string entry(const string &href, const string &etag, bool dir) {
    return "<D:response><D:href>" + href + "</D:href><D:getetag>" + etag + "</D:getetag><D:getcontentlength>0</D:getcontentlength>" +
           (dir ? "<D:collection/>" : "") + "</D:response>";
}
static string entries(const string &all) { return reply("207 Multi-Status", all + "</D:multistatus>"); }

/* ---- helpers ---- */
static string slurp(const string &p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
static void spit(const string &p, const string &d) { std::ofstream(p, std::ios::binary | std::ios::trunc) << d; }
static bool exists(const string &p) { struct stat st; return !lstat(p.c_str(), &st); }
static string noise(size_t n, unsigned seed) {
    std::mt19937 g(seed);
    string s(n, 0);
    for (auto &c : s) c = (char)g();
    return s;
}
static int put(sf::Share &s, const string &p, const string &d, int flags = O_WRONLY | O_CREAT | O_TRUNC) {
    sf::Handle *h = nullptr;
    int r = s.create(p, flags, h);
    if (r) return r;
    for (size_t at = 0; at < d.size() && r >= 0;) {
        r = (int)s.write(*h, d.data() + at, std::min<size_t>(131072, d.size() - at), (off_t)at);
        if (r > 0) at += (size_t)r;
    }
    int f = s.flush(*h);
    s.release(h);
    return r < 0 ? r : f;
}
static int get(sf::Share &s, const string &p, string &d, size_t chunk = 131072) {
    d.clear();
    sf::Handle *h = nullptr;
    int r = s.open(p, O_RDONLY, h);
    if (r) return r;
    std::vector<char> buf(chunk);
    while ((r = (int)s.read(*h, buf.data(), chunk, (off_t)d.size())) > 0) d.append(buf.data(), (size_t)r);
    s.release(h);
    return r;
}
static int unsaved() {
    int n = 0;
    if (FILE *p = popen(("ls -A '" + base + "/staging/unsaved' 2>/dev/null").c_str(), "r")) {
        char l[1024];
        while (fgets(l, sizeof l, p)) n++;
        pclose(p);
    }
    return n;
}
static int leftovers() { // the server's temporary files
    int n = 0;
    if (FILE *p = popen(("find '" + root + "' -name '.sfdav-*'").c_str(), "r")) {
        char l[1024];
        while (fgets(l, sizeof l, p)) n++;
        pclose(p);
    }
    return n;
}
static sf::Options options(int port) {
    sf::Options o;
    o.host = "127.0.0.1", o.port = port, o.staging = base + "/staging";
    o.stall_ms = 700, o.connect_ms = 700, o.attr_ms = 150, o.down_ms = 100;
    return o;
}
static void expire() { usleep(200000); }

/* ---- tests ---- */
static void names(sf::Share &s) {
    const char *list[] = {"plain", "with space", "100%", "%41", "a%2Fb", "ünï-日本-🎵", "e\xcc\x81", "#hash?query&x=1", "quote'\"<b>&amp;", "semi;colon:x", "tab\there",
                          "ctrl\x01x", "back\\slash", "+plus", ".hidden", " lead", "trail ", "...",
#ifndef __APPLE__ // macOS stores valid UTF-8 names only
                          "bad\xff utf8",
#endif
    };
    EQ(s.mkdir("/names é %"), 0);
    std::map<string, int> want;
    for (const char *n : list) {
        string p = string("/names é %/") + n;
        EQ(put(s, p, n), 0);
        CHECK(slurp(root + p) == n);
        string d;
        EQ(get(s, p, d), 0);
        CHECK(d == n);
        want[n]++;
    }
    sf::Listing l;
    EQ(s.list("/names é %", l), 0);
    EQ(l.size(), want.size());
    for (auto &k : l) CHECK(want.count(k.first) && k.second.size == (long long)k.first.size() && !k.second.dir);
    for (const char *n : list) {
        string p = string("/names é %/") + n;
        EQ(s.rename(p, p + "é%"), 0);
        EQ(s.unlink(p + "é%"), 0);
    }
    EQ(s.rmdir("/names é %"), 0);
    CHECK(!exists(root + "/names é %"));
    EQ(put(s, "/" + string(255, 'n'), "x"), 0);
    EQ(s.unlink("/" + string(255, 'n')), 0);
    EQ(put(s, "/" + string(256, 'n'), "x"), -ENAMETOOLONG);
    EQ(put(s, "/" + string(3000, '%'), "x"), -ENAMETOOLONG);
}
static void basics(sf::Share &s) {
    sf::Attr a;
    EQ(s.getattr("/", a), 0);
    CHECK(a.dir);
    EQ(s.getattr("/none", a), -ENOENT);
    EQ(s.getattr("/_drop", a), -ENOENT);
    EQ(s.mkdir("/_out"), -EACCES);
    EQ(s.mkdir("/d"), 0);
    EQ(s.mkdir("/d"), -EEXIST);
    EQ(s.mkdir("/no/d"), -ENOENT);
    EQ(put(s, "/no/f", "x"), -ENOENT);
    EQ(put(s, "/d/f", "one"), 0);
    EQ(s.getattr("/d/f", a), 0);
    EQ(a.size, 3);
    CHECK(!a.dir && llabs((long long)a.mtime - time(nullptr)) <= 2);
    EQ(put(s, "/d/f", "x", O_WRONLY | O_CREAT | O_EXCL), -EEXIST);
    CHECK(slurp(root + "/d/f") == "one");
    EQ(put(s, "/d/f", "two!"), 0);
    CHECK(slurp(root + "/d/f") == "two!");
    EQ(s.rmdir("/d"), -ENOTEMPTY);
    CHECK(exists(root + "/d/f"));
    EQ(s.unlink("/d"), -EISDIR);
    CHECK(exists(root + "/d/f"));
    EQ(s.rmdir("/d/f"), -ENOTDIR);
    EQ(s.unlink("/d/none"), -ENOENT);
    EQ(s.rmdir("/"), -EBUSY);
    sf::Listing l;
    EQ(s.list("/d/f", l), -ENOTDIR);
    EQ(s.list("/none", l), -ENOENT);
    sf::Handle *h = nullptr;
    EQ(s.open("/d", O_RDONLY, h), -EISDIR);
    EQ(s.open("/none", O_RDONLY, h), -ENOENT);
    spit(root + "/ro", "keep");
    chmod((root + "/ro").c_str(), 0444);
    EQ(s.open("/ro", O_WRONLY, h), -EACCES);
    EQ(s.truncate("/ro", 0), -EACCES);
    CHECK(slurp(root + "/ro") == "keep");
    chmod((root + "/d").c_str(), 0555);
    if (geteuid()) EQ(put(s, "/d/new", "x"), -EACCES);
    chmod((root + "/d").c_str(), 0755);
    struct timespec old[2] = {{784111777, 0}, {784111777, 0}}; // the date in RFC 7231: Sun, 06 Nov 1994 08:49:37
    utimensat(AT_FDCWD, (root + "/ro").c_str(), old, 0);
    expire();
    EQ(s.getattr("/ro", a), 0);
    EQ(a.mtime, 784111777);
    CHECK(a.readonly);
    EQ(sf::parse_date("Thu, 29 Feb 2024 23:59:59 GMT"), 1709251199);
    EQ(sf::parse_date("Thu, 01 Jan 1970 00:00:00 GMT"), 0);
    EQ(symlink("/etc", (root + "/away").c_str()), 0);
    EQ(symlink("d", (root + "/inside").c_str()), 0);
    EQ(s.getattr("/away", a), -EACCES);
    EQ(s.getattr("/inside/f", a), 0);
    unlink((root + "/away").c_str()), unlink((root + "/inside").c_str());
    EQ(s.unlink("/ro"), 0);
    EQ(s.unlink("/d/f"), 0);
    EQ(s.rmdir("/d"), 0);
}
static void renames(sf::Share &s) {
    EQ(put(s, "/a", "A"), 0), EQ(put(s, "/b", "B"), 0);
    EQ(s.mkdir("/e1"), 0), EQ(s.mkdir("/e2"), 0), EQ(s.mkdir("/full"), 0), EQ(put(s, "/full/x", "X"), 0);
    EQ(s.rename("/a", "/b"), 0);
    CHECK(slurp(root + "/b") == "A" && !exists(root + "/a"));
    EQ(s.rename("/none", "/b"), -ENOENT);
    EQ(s.rename("/b", "/no/b"), -ENOENT);
    EQ(s.rename("/b", "/full"), -EISDIR);
    EQ(s.rename("/e1", "/b"), -ENOTDIR);
    EQ(s.rename("/e1", "/full"), -ENOTEMPTY);
    CHECK(slurp(root + "/full/x") == "X" && slurp(root + "/b") == "A");
    EQ(s.rename("/e1", "/e2"), 0);
    CHECK(!exists(root + "/e1"));
    EQ(s.rename("/full", "/full/in"), -EINVAL);
    EQ(s.rename("/full", "/moved é%"), 0);
    sf::Attr a;
    EQ(s.getattr("/moved é%/x", a), 0);
    EQ(s.getattr("/full/x", a), -ENOENT);
    // Renamed while open and dirty, together with its folder: the data follows.
    sf::Handle *h = nullptr;
    EQ(s.open("/moved é%/x", O_RDWR, h), 0);
    EQ(s.write(*h, "yy", 2, 1), 2);
    EQ(s.rename("/moved é%", "/m2"), 0);
    EQ(s.flush(*h), 0);
    s.release(h);
    CHECK(slurp(root + "/m2/x") == "Xyy" && !exists(root + "/moved é%"));
    // Deleted while open: the data goes nowhere, and the name does not come back.
    EQ(s.open("/m2/x", O_RDWR, h), 0);
    EQ(s.write(*h, "zz", 2, 0), 2);
    EQ(s.unlink("/m2/x"), 0);
    char c[8];
    EQ(s.read(*h, c, 8, 0), 3);
    EQ(s.flush(*h), 0);
    s.release(h);
    CHECK(!exists(root + "/m2/x"));
    EQ(s.rmdir("/m2"), 0), EQ(s.rmdir("/e2"), 0), EQ(s.unlink("/b"), 0);
}
// Links on the Mac give one file several names. The server deletes what a MOVE lands on, so these must be told apart.
static void links(sf::Share &s) {
    string d1 = root + "/dir1", d2 = root + "/dir2";
    mkdir(d1.c_str(), 0755), mkdir(d2.c_str(), 0755), mkdir((d2 + "/foo").c_str(), 0755);
    spit(d2 + "/foo/precious", "p");
    EQ(symlink("../dir2/foo", (d1 + "/foo").c_str()), 0); // the same name in another folder
    EQ(s.rename("/dir1/foo", "/dir2/foo"), -EEXIST);
    CHECK(slurp(d2 + "/foo/precious") == "p");
    CHECK(exists(d1 + "/foo"));
    if (!exists(d2 + "/FOO")) { // the same folder, where the disk tells upper and lower case apart
        EQ(symlink("foo", (d2 + "/FOO").c_str()), 0);
        EQ(s.rename("/dir2/FOO", "/dir2/foo"), -EEXIST);
        CHECK(slurp(d2 + "/foo/precious") == "p");
        unlink((d2 + "/FOO").c_str());
    }
    spit(d2 + "/file", "f"); // a link onto its own file
    EQ(symlink("file", (d2 + "/link").c_str()), 0);
    EQ(s.rename("/dir2/link", "/dir2/file"), -EEXIST);
    CHECK(slurp(d2 + "/file") == "f");
    EQ(put(s, "/dir2/link", "saved"), -ESTALE); // saving through a link would replace the link: refused
    CHECK(slurp(d2 + "/file") == "f");
    struct stat st;
    CHECK(!lstat((d2 + "/link").c_str(), &st) && S_ISLNK(st.st_mode));
    EQ(symlink("../dir1", (d2 + "/away").c_str()), 0); // a link to a folder that is not empty, as the target
    EQ(s.mkdir("/e"), 0);
    EQ(s.rename("/e", "/dir2/away"), -ENOTEMPTY);
    EQ(s.rmdir("/dir2/away"), -ENOTEMPTY);
    EQ(s.rmdir("/e"), 0);
#ifndef __APPLE__ // which refuses to make such a path
    // The server leaves names out of a listing when their whole path is too long for it: that folder is not empty.
    string deep;
    for (int i = 0; i < 5; i++) {
        deep += "/";
        for (int k = 0; k < 125; k++) deep += "é";
        mkdir((root + deep).c_str(), 0755);
    }
    string inside;
    for (int k = 0; k < 125; k++) inside += "ü";
    spit(root + deep + "/" + inside, "precious");
    CHECK(exists(root + deep + "/" + inside));
    sf::Listing l;
    EQ(s.list(deep, l), 0);
    EQ(l.size(), 0);
    CHECK(s.rmdir(deep) < 0);
    EQ(s.mkdir("/e"), 0);
    CHECK(s.rename("/e", deep) < 0);
    CHECK(slurp(root + deep + "/" + inside) == "precious");
    s.rmdir("/e");
    CHECK(!system(("rm -rf '" + root + deep.substr(0, 251) + "'").c_str()));
#endif
    CHECK(!system(("rm -rf '" + d1 + "' '" + d2 + "'").c_str()));
    // A Mac disk finds a file under any case: "f" and "F" are one entry, which the server may rename in place.
    std::atomic<int> moved{0};
    sf::Share mac(options(fake([&](const string &rq) {
        if (!rq.compare(0, 5, "MOVE ")) return rq.find("Overwrite: T") == string::npos ? reply("412 No") : (moved++, reply("204 OK"));
        if (rq.find("Depth: 1") != string::npos) return entries(entry("/", "\"1-0-0\"", true) + entry("/f", "\"7-0-0\"", false) + entry("/g", "\"8-0-0\"", false));
        return rq.compare(0, 9, "PROPFIND ") ? reply("204 OK") : entries(entry("/f", "\"7-0-0\"", false));
    })));
    EQ(mac.rename("/f", "/F"), 0);
    EQ(moved, 1);
    EQ(mac.rename("/x/f", "/y/F"), -EEXIST);
    EQ(moved, 1);
}
// A file that is opened or made while its name is being changed. The proxy decides who is in the middle.
static void races(sf::Share &s) {
    sf::Handle *h = nullptr;
    std::atomic<bool> done{false};
    int r = 0, q = 0;
    auto meanwhile = [&](const string &text, bool reply, std::function<int()> first, std::function<int()> second) {
        done = false, h = nullptr;
        faults.hold(text, reply);
        std::thread a([&] { r = first(); });
        CHECK(faults.wait_held());
        std::thread b([&] { q = second(); done = true; });
        usleep(150000);
        bool early = done;
        faults.let_go();
        a.join(), b.join();
        return early;
    };
    auto finish = [&](const char *text) {
        if (!h) return 0;
        s.write(*h, text, strlen(text), 0);
        int f = s.flush(*h);
        s.release(h), h = nullptr;
        return f;
    };
    // Opened while being deleted, and deleted while being opened: it stays deleted.
    EQ(put(s, "/f", "x"), 0);
    meanwhile("DELETE /f ", false, [&] { return s.unlink("/f"); }, [&] { return s.open("/f", O_WRONLY | O_TRUNC, h); });
    EQ(r, 0), EQ(q, -ENOENT);
    finish("late");
    CHECK(!exists(root + "/f"));
    s.unlink("/f");
    EQ(put(s, "/f", "x"), 0);
    meanwhile("PROPFIND /f ", true, [&] { return s.open("/f", O_WRONLY | O_TRUNC, h); }, [&] { return s.unlink("/f"); });
    EQ(r, 0), EQ(q, 0);
    EQ(finish("late"), 0);
    CHECK(!exists(root + "/f"));
    s.unlink("/f");
    // The target of a rename opened meanwhile: before or after it, but not in the middle.
    EQ(put(s, "/a", "A"), 0), EQ(put(s, "/b", "B"), 0);
    CHECK(!meanwhile("Overwrite: T", false, [&] { return s.rename("/a", "/b"); }, [&] { return s.open("/b", O_RDWR, h); }));
    EQ(r, 0), EQ(q, 0);
    char c = 0;
    if (h) EQ(s.read(*h, &c, 1, 0), 1);
    EQ(c, 'A');
    EQ(finish("C"), 0);
    CHECK(slurp(root + "/b") == "C");
    // A file in a folder that is being renamed: opened under the old name before, or not at all.
    EQ(s.mkdir("/d1"), 0), EQ(put(s, "/d1/x", "x"), 0);
    meanwhile("MOVE /d1 ", false, [&] { return s.rename("/d1", "/d2"); }, [&] { return s.open("/d1/x", O_RDWR, h); });
    EQ(r, 0), EQ(q, -ENOENT);
    finish("y");
    meanwhile("PROPFIND /d2/x ", true, [&] { return s.open("/d2/x", O_RDWR, h); }, [&] { return s.rename("/d2", "/d3"); });
    EQ(r, 0), EQ(q, 0);
    EQ(finish("z"), 0);
    CHECK(slurp(root + "/d3/x") == "z");
    // A file made in a folder that was just seen to be empty must not go down with it.
    EQ(s.mkdir("/e"), 0);
    meanwhile("DELETE /e ", false, [&] { return s.rmdir("/e"); }, [&] { return put(s, "/e/new", "n"); });
    CHECK((!r && q < 0) || slurp(root + "/e/new") == "n");
    EQ(s.mkdir("/e1"), 0), s.mkdir("/e");
    meanwhile("Overwrite: T", false, [&] { return s.rename("/e1", "/e"); }, [&] { return put(s, "/e/new", "n"); });
    CHECK(q < 0 || slurp(root + "/e/new") == "n");
    s.unlink("/e/new"), s.rmdir("/e"), s.rmdir("/e1");
    // The answer to a rename is lost: an open target must not be written over the file that did move there.
    EQ(put(s, "/a", "A"), 0);
    EQ(s.open("/b", O_WRONLY | O_TRUNC, h), 0);
    EQ(s.write(*h, "old", 3, 0), 3);
    faults.hold("Overwrite: T", true);
    std::thread t([&] { r = s.rename("/a", "/b"); });
    CHECK(faults.wait_held());
    usleep(900000); // longer than the client waits
    faults.let_go();
    t.join();
    CHECK(r < 0);
    EQ(s.flush(*h), -ESTALE);
    s.release(h);
    CHECK(slurp(root + "/b") == "A");
    EQ(s.unlink("/b"), 0), EQ(s.unlink("/d3/x"), 0), EQ(s.rmdir("/d3"), 0);
}
static void odd_names(sf::Share &) {
    for (const char *name : {"%2E%2E", "%2e", ".."}) {
        sf::Share odd(options(fake([=](const string &rq) {
            return rq.compare(0, 9, "PROPFIND ") ? reply("204 OK") : entries(entry("/dir/", "\"1-0-0\"", true) + entry(string("/dir/") + name, "\"2-0-0\"", true));
        })));
        sf::Listing l;
        EQ(odd.list("/dir", l), -EPROTO);
        CHECK(l.empty());
        EQ(odd.rmdir("/dir"), -EPROTO);
    }
}
static void staging_folder(sf::Share &) {
    string t = base + "/private", u = base + "/elsewhere";
    CHECK(sf::make_staging(t + "/a/b"));
    CHECK(sf::make_staging(t + "/a/b")); // again
    CHECK(sf::make_staging(t + "/a/b/"));
    mkdir(u.c_str(), 0700);
    EQ(symlink(u.c_str(), (t + "/link").c_str()), 0);
    CHECK(!sf::make_staging(t + "/link"));
    CHECK(!sf::make_staging(t + "/link/"));
    EQ(symlink(u.c_str(), (t + "/a/b/unsaved").c_str()), 0);
    CHECK(!sf::make_staging(t + "/a/b"));
    unlink((t + "/a/b/unsaved").c_str());
    chmod((t + "/a/b").c_str(), 0777);
    CHECK(!sf::make_staging(t + "/a/b"));
    chmod((t + "/a/b").c_str(), 0755);
    CHECK(sf::make_staging(t + "/a/b"));
    if (geteuid()) CHECK(!sf::make_staging("/tmp") && !sf::make_staging("/"));
    spit(t + "/file", "");
    CHECK(!sf::make_staging(t + "/file"));
}
static void editing(sf::Share &s) {
    string big = noise(3000000, 1), d;
    EQ(put(s, "/big", big), 0);
    CHECK(slurp(root + "/big") == big);
    sf::Handle *h = nullptr, *g = nullptr;
    EQ(s.open("/big", O_RDWR, h), 0);
    EQ(s.write(*h, "middle", 6, 1500000), 6);
    big.replace(1500000, 6, "middle");
    EQ(s.open("/big", O_RDONLY, g), 0); // another handle sees it before it is saved
    char c[6];
    EQ(s.read(*g, c, 6, 1500000), 6);
    CHECK(!memcmp(c, "middle", 6));
    s.release(g);
    CHECK(slurp(root + "/big") != big);
    EQ(s.flush(*h), 0);
    CHECK(slurp(root + "/big") == big);
    int puts = faults.n("PUT");
    EQ(s.flush(*h), 0); // nothing new: no traffic
    EQ(faults.n("PUT"), puts);
    EQ(s.truncate(*h, 1000), 0);
    EQ(s.truncate(*h, 2000), 0);
    big.resize(1000), big.resize(2000);
    sf::Attr a;
    EQ(s.getattr("/big", a), 0);
    EQ(a.size, 2000);
    s.release(h); // no flush: release saves too
    CHECK(slurp(root + "/big") == big);
    EQ(s.open("/big", O_WRONLY | O_APPEND, h), 0);
    EQ(s.write(*h, "end", 3, 0), 3);
    EQ(s.flush(*h), 0), s.release(h);
    CHECK(slurp(root + "/big") == big + "end");
    EQ(s.truncate("/big", 5), 0);
    CHECK(slurp(root + "/big") == big.substr(0, 5));
    EQ(s.truncate("/big", 7), 0);
    CHECK(slurp(root + "/big") == big.substr(0, 5) + string(2, 0));
    EQ(s.truncate("/big", 0), 0);
    CHECK(exists(root + "/big") && slurp(root + "/big").empty());
    EQ(get(s, "/big", d), 0);
    CHECK(d.empty());
    EQ(s.open("/big", O_WRONLY, h), 0); // past the end: a hole of zeros
    EQ(s.write(*h, "x", 1, 100000), 1);
    EQ(s.flush(*h), 0), s.release(h);
    CHECK(slurp(root + "/big") == string(100000, 0) + "x");
    EQ(s.unlink("/big"), 0);
}
static void changed_on_mac(sf::Share &s) {
    string d;
    spit(root + "/m", "first");
    EQ(get(s, "/m", d), 0);
    spit(root + "/m", "second version");
    EQ(get(s, "/m", d), 0); // every open looks again
    CHECK(d == "second version");
    // Replaced under a reader: never a mixture inside one read.
    string v1 = noise(400000, 2), v2 = noise(500000, 3);
    spit(root + "/m", v1);
    sf::Handle *h = nullptr;
    EQ(s.open("/m", O_RDONLY, h), 0);
    std::vector<char> b(300000);
    EQ(s.read(*h, b.data(), 1000, 0), 1000);
    spit(root + "/m.new", v2), rename((root + "/m.new").c_str(), (root + "/m").c_str());
    EQ(s.read(*h, b.data(), 300000, 100000), 300000);
    CHECK(!memcmp(b.data(), v2.data() + 100000, 300000));
    s.release(h);
    // Growing, as a log does.
    EQ(s.open("/m", O_RDONLY, h), 0);
    EQ(s.read(*h, b.data(), 100, 500000), 0);
    { std::ofstream f(root + "/m", std::ios::app); f << "more"; }
    expire();
    EQ(s.read(*h, b.data(), 100, 500000), 4);
    s.release(h);
    // Edited on both sides: the Mac's version stays, the guest hears about it and its version is kept.
    int before = unsaved();
    EQ(s.open("/m", O_RDWR, h), 0);
    EQ(s.write(*h, "guest", 5, 0), 5);
    spit(root + "/m", "mac");
    EQ(s.flush(*h), -ESTALE);
    s.release(h);
    CHECK(slurp(root + "/m") == "mac");
    EQ(unsaved(), before + 1);
    // The same for a file made here and still open: after its first save, and even before it.
    for (int saved = 0; saved < 2; saved++) {
        EQ(s.create("/made", O_RDWR, h), 0);
        if (saved) { EQ(s.write(*h, "one", 3, 0), 3); EQ(s.flush(*h), 0); EQ(s.write(*h, "two", 3, 3), 3); EQ(s.flush(*h), 0); }
        EQ(s.write(*h, "guest", 5, 0), 5);
        spit(root + "/made", "written on the Mac");
        EQ(s.flush(*h), -ESTALE);
        s.release(h);
        CHECK(slurp(root + "/made") == "written on the Mac");
        EQ(s.unlink("/made"), 0);
    }
    // Also when the program began by emptying the file: it never saw what the Mac wrote since.
    before = unsaved();
    EQ(s.open("/m", O_WRONLY | O_TRUNC, h), 0);
    EQ(s.write(*h, "guest", 5, 0), 5);
    spit(root + "/m", "mac again");
    EQ(s.flush(*h), -ESTALE);
    s.release(h);
    CHECK(slurp(root + "/m") == "mac again");
    EQ(unsaved(), before + 1);
    // Emptied through a file that was open for long: the version there now is meant.
    EQ(s.open("/m", O_RDWR, h), 0);
    spit(root + "/m", "a later version");
    expire();
    EQ(s.truncate(*h, 0), 0);
    EQ(s.flush(*h), 0);
    s.release(h);
    CHECK(slurp(root + "/m").empty());
    // Deleted on the Mac and made anew here while still open: the old file must not land on the new one.
    for (int dirty = 0; dirty < 2; dirty++) {
        EQ(put(s, "/again", "first"), 0);
        before = unsaved();
        EQ(s.open("/again", dirty ? O_RDWR | O_TRUNC : O_RDWR, h), 0);
        if (dirty) EQ(s.write(*h, "old", 3, 0), 3);
        unlink((root + "/again").c_str());
        EQ(put(s, "/again", "new"), 0);
        if (!dirty) EQ(s.write(*h, "old", 3, 0), -ESTALE);
        EQ(s.flush(*h), dirty ? -ESTALE : 0);
        s.release(h);
        CHECK(slurp(root + "/again") == "new");
        EQ(unsaved(), before + dirty);
        EQ(s.unlink("/again"), 0);
    }
    // Replaced by a folder: unlink must not delete what is in it.
    sf::Attr a;
    EQ(s.getattr("/m", a), 0);
    unlink((root + "/m").c_str()), mkdir((root + "/m").c_str(), 0755), spit(root + "/m/precious", "p");
    EQ(s.unlink("/m"), -EISDIR);
    CHECK(exists(root + "/m/precious"));
    EQ(s.unlink("/m/precious"), 0), EQ(s.rmdir("/m"), 0);
}
static void caching(sf::Share &s) {
    string big = noise(20 << 20, 4), d;
    spit(root + "/c", big);
    int n = faults.n("GET");
    EQ(get(s, "/c", d), 0);
    CHECK(d == big);
    int gets = faults.n("GET") - n;
    printf("  20 MiB read in 128 KiB pieces: %d GETs\n", gets);
    CHECK(gets <= 20); // read ahead
    n = faults.n("GET");
    EQ(get(s, "/c", d, 7777), 0);
    CHECK(d == big);
    EQ(faults.n("GET"), n); // all of it from the cache
    sf::Handle *h = nullptr;
    EQ(s.open("/c", O_RDONLY, h), 0);
    std::mt19937 g(5);
    bool same = true;
    for (int i = 0; i < 300; i++) {
        size_t off = g() % (big.size() + 5000), len = g() % 200000 + 1;
        std::vector<char> b(len);
        ssize_t k = s.read(*h, b.data(), len, (off_t)off);
        size_t want = off >= big.size() ? 0 : std::min(len, big.size() - off);
        same &= k == (ssize_t)want && !memcmp(b.data(), big.data() + std::min(off, big.size()), want);
    }
    CHECK(same);
    s.release(h);
    for (int i = 0; i < 500; i++) spit(root + "/many" + std::to_string(i), "x");
    sf::Listing l;
    EQ(s.list("/", l), 0);
    EQ(l.size(), 501);
    n = faults.n("PROPFIND");
    sf::Attr a;
    for (auto &k : l) EQ(s.getattr("/" + k.first, a), 0);
    CHECK(faults.n("PROPFIND") - n < 100); // "ls -l" does not ask for every file
    for (int i = 0; i < 500; i++) unlink((root + "/many" + std::to_string(i)).c_str());
    EQ(s.unlink("/c"), 0);
}
static void lost_connections(sf::Share &s) {
    string data = noise(2000000, 6), d;
    EQ(put(s, "/keep", "old contents"), 0);
    // The upload breaks in the middle: an error, the old file whole, no debris, the data kept on this side.
    int before = unsaved();
    sf::Handle *h = nullptr;
    EQ(s.open("/keep", O_WRONLY | O_TRUNC, h), 0);
    EQ(s.write(*h, data.data(), data.size(), 0), data.size());
    faults.cut_up = 700000;
    CHECK(s.flush(*h) < 0);
    usleep(100000);
    CHECK(slurp(root + "/keep") == "old contents");
    EQ(leftovers(), 0);
    EQ(s.flush(*h), 0); // the program tries again and it works
    CHECK(slurp(root + "/keep") == data);
    EQ(s.write(*h, "NEW", 3, 0), 3);
    faults.cut_up = 700000;
    CHECK(s.flush(*h) < 0);
    s.release(h);
    CHECK(slurp(root + "/keep") == data);
    EQ(unsaved(), before + 1);
    // Every cut point of a small save: success is only reported for a whole file, and it is always old or new.
    int ok = 0, bad = 0;
    for (int cut = 0; cut < 700; cut += 13) {
        spit(root + "/keep", "before");
        string text = "after " + std::to_string(cut) + string(200, '.');
        EQ(s.open("/keep", O_WRONLY | O_TRUNC, h), 0);
        EQ(s.write(*h, text.data(), text.size(), 0), text.size());
        faults.cut_up = cut;
        int r = s.flush(*h);
        faults.cut_up = -1;
        usleep(3000);
        string now = slurp(root + "/keep");
        if (!r) ok++, CHECK(now == text);
        else bad++, CHECK(now == "before" || now == text);
        s.release(h);
    }
    printf("  saves cut at 54 points: %d reported saved, %d reported failed\n", ok, bad);
    CHECK(ok > 0 && bad > 10);
    // The answer is lost: not a success, whatever happened there.
    for (const char *m : {"PUT", "DELETE", "MKCOL", "MOVE"}) {
        spit(root + "/keep", "k");
        faults.lose(m);
        int r = !strcmp(m, "PUT") ? put(s, "/fresh", "f") : !strcmp(m, "DELETE") ? s.unlink("/keep") : !strcmp(m, "MKCOL") ? s.mkdir("/dir") : s.rename("/keep", "/kept");
        EQ(r, -ECONNRESET);
    }
    EQ(s.rmdir("/dir"), 0), EQ(s.unlink("/kept"), 0), EQ(s.unlink("/fresh"), 0);
    // Reading survives a dropped connection by asking again; a body cut short is never handed out as the whole.
    spit(root + "/r", data);
    faults.cut_down = 300000;
    EQ(get(s, "/r", d), 0);
    CHECK(d == data);
    faults.cut_down = 900000;
    EQ(s.open("/r", O_RDWR, h), 0);
    EQ(s.write(*h, "!", 1, 0), 1); // fetches the file first
    EQ(s.flush(*h), 0), s.release(h);
    CHECK(slurp(root + "/r") == "!" + data.substr(1));
    // Connections refused at the server's limit: tried again, also for changes, and carried out once.
    expire();
    sf::Share fresh(options(proxy(serve(root))));
    faults.refuse = 2;
    EQ(fresh.mkdir("/once"), 0);
    faults.refuse = 2;
    sf::Share fresh2(options(proxy(serve(root))));
    sf::Attr a;
    EQ(fresh2.getattr("/once", a), 0);
    EQ(s.rmdir("/once"), 0), EQ(s.unlink("/r"), 0);
}
static void no_hangs(sf::Share &s) {
    EQ(put(s, "/h", "h"), 0);
    sf::Handle *h = nullptr;
    EQ(s.open("/h", O_RDWR, h), 0);
    EQ(s.write(*h, "x", 1, 0), 1);
    expire();
    faults.stall = true;
    long long t = sf::now_ms();
    sf::Attr a;
    EQ(s.getattr("/other", a), -ETIMEDOUT);
    EQ(s.mkdir("/other"), -ETIMEDOUT);
    EQ(s.flush(*h), -ETIMEDOUT);
    CHECK(sf::now_ms() - t < 5000);
    faults.stall = false;
    EQ(s.flush(*h), 0);
    s.release(h);
    CHECK(slurp(root + "/h") == "x");
    EQ(s.unlink("/h"), 0);
    s.rmdir("/other");
    // Nobody there at all.
    int port, l = listen_on(port);
    close(l);
    sf::Share none(options(port));
    EQ(none.getattr("/", a), -ECONNREFUSED);
    EQ(none.mkdir("/x"), -ECONNREFUSED);
    // Not a WebDAV server: errors, not nonsense.
    int p2, l2 = listen_on(p2);
    std::thread([=] { for (int fd; (fd = accept(l2, nullptr, nullptr)) >= 0;) { send(fd, "SSH-2.0-hello\r\n\r\n", 17, MSG_NOSIGNAL); usleep(20000); close(fd); } }).detach();
    sf::Share odd(options(p2));
    EQ(odd.getattr("/", a), -EPROTO);
}
static void no_staging(sf::Share &s) { // nowhere to keep changes: writing fails, reading works
    sf::Options o = options(serve(root));
    o.staging = base + "/not-there";
    sf::Share t(o);
    string d;
    EQ(put(s, "/f", "data"), 0);
    sf::Handle *h = nullptr;
    EQ(t.open("/f", O_RDWR, h), 0);
    EQ(t.write(*h, "x", 1, 0), -EIO);
    t.release(h);
    EQ(get(t, "/f", d), 0);
    CHECK(d == "data" && slurp(root + "/f") == "data");
    EQ(s.unlink("/f"), 0);
}
static void many_shares() {
    mkdir((base + "/s1").c_str(), 0755), mkdir((base + "/s2").c_str(), 0755);
    sf::Share s(options(serve("Docs é=" + base + "/s1:" + base + "/s2")));
    sf::Listing l;
    EQ(s.list("/", l), 0);
    EQ(l.size(), 2);
    CHECK(l.size() == 2 && l[0].first == "Docs é" && l[1].first == "s2");
    EQ(put(s, "/Docs é/f", "data"), 0);
    EQ(s.rename("/Docs é/f", "/s2/f"), -EXDEV);
    EQ(s.rename("/Docs é/f", "/Docs é/g"), 0);
    EQ(s.rename("/Docs é/g", "/top"), -EACCES);
    EQ(s.rename("/s2", "/s3"), -EACCES);
    EQ(put(s, "/top", "x"), -EACCES);
    EQ(s.mkdir("/top"), -EACCES);
    EQ(s.unlink("/Docs é"), -EISDIR);
    EQ(s.rmdir("/s2"), -EACCES); // even an empty one stays
    CHECK(slurp(base + "/s1/g") == "data");
    // Nothing shared.
    sf::Share none(options(serve("")));
    sf::Attr a;
    CHECK(none.getattr("/", a) < 0);
    EQ(put(none, "/f", "x"), -EACCES);
}
static void together(sf::Share &s) {
    std::atomic<int> bad{0};
    std::vector<std::thread> ts;
    string shared = noise(5 << 20, 9);
    spit(root + "/shared", shared);
    for (int t = 0; t < 12; t++)
        ts.emplace_back([&, t] {
            string dir = "/t" + std::to_string(t), d;
            if (s.mkdir(dir)) bad++;
            for (int i = 0; i < 15; i++) {
                string p = dir + "/" + std::to_string(i), want = noise((size_t)(1000 + 40000 * (i % 5)), (unsigned)(t * 100 + i));
                if (put(s, p + ".tmp", want) || s.rename(p + ".tmp", p) || get(s, p, d) || d != want) bad++;
                if (i % 5 == 0 && (get(s, "/shared", d) || d != shared)) bad++;
                if (s.unlink(p)) bad++;
            }
            if (s.rmdir(dir)) bad++;
        });
    for (auto &t : ts) t.join();
    EQ(bad, 0);
    EQ(s.unlink("/shared"), 0);
    // Everybody at the same few names: any order will do, but nothing hangs and every file is one whole save.
    ts.clear();
    for (int t = 0; t < 8; t++)
        ts.emplace_back([&, t] {
            std::mt19937 g((unsigned)t);
            const char *names[] = {"/p", "/q", "/p/a", "/p/b", "/q/a", "/q/b", "/r"};
            for (int i = 0; i < 300; i++) {
                string a = names[g() % 7], b = names[g() % 7], d;
                switch (g() % 6) {
                case 0: s.mkdir(a); break;
                case 1: s.rename(a, b); break;
                case 2: s.unlink(a); break;
                case 3: s.rmdir(a); break;
                case 4: put(s, a, string(5000, (char)('a' + t))); break;
                default: if (!get(s, a, d) && !d.empty() && (d.size() != 5000 || d != string(5000, d[0]))) bad++;
                }
            }
        });
    for (auto &t : ts) t.join();
    EQ(bad, 0);
    std::function<void(const string &)> clear = [&](const string &dir) { // renames may have nested them deeply
        sf::Listing in;
        EQ(s.list(dir, in), 0);
        for (auto &k : in) {
            string p = sf::join(dir, k.first);
            if (k.second.dir) clear(p);
            EQ(k.second.dir ? s.rmdir(p) : s.unlink(p), 0);
        }
    };
    clear("/");
    sf::Listing l;
    EQ(s.list("/", l), 0);
    EQ(l.size(), 0);
    EQ(leftovers(), 0);
}
static void large(sf::Share &s) { // beyond 32 bits; sparse on both sides of the wire where the disk allows it
    const long long size = (4LL << 30) + 12345;
    sf::Handle *h = nullptr;
    EQ(s.create("/large", O_WRONLY | O_CREAT, h), 0);
    EQ(s.write(*h, "start", 5, 0), 5);
    EQ(s.write(*h, "end", 3, size - 3), 3);
    long long t = sf::now_ms();
    EQ(s.flush(*h), 0);
    printf("  4 GiB up: %lld ms\n", sf::now_ms() - t);
    s.release(h);
    sf::Attr a;
    expire();
    EQ(s.getattr("/large", a), 0);
    EQ(a.size, size);
    EQ(s.open("/large", O_RDONLY, h), 0);
    char c[8];
    EQ(s.read(*h, c, 8, size - 3), 3);
    CHECK(!memcmp(c, "end", 3));
    s.release(h);
    EQ(s.unlink("/large"), 0);
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s EMPTY_FOLDER [TEST...]\n", argv[0]), 2;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    base = argv[1], root = base + "/root";
    mkdir(root.c_str(), 0755), mkdir((base + "/staging").c_str(), 0755);
    sf::Share s(options(proxy(serve(root))));
    static const struct { const char *name; void (*run)(sf::Share &); } tests[] = {
        {"basics", basics}, {"names", names}, {"renames", renames}, {"links", links}, {"races", races}, {"odd names", odd_names}, {"staging folder", staging_folder},
        {"editing", editing}, {"changed on the Mac", changed_on_mac},
        {"caching", caching}, {"lost connections", lost_connections}, {"no hangs", no_hangs}, {"no staging folder", no_staging},
        {"several shares", [](sf::Share &) { many_shares(); }}, {"together", together}, {"large", large}};
    for (auto &t : tests) {
        if (argc > 2 && std::none_of(argv + 2, argv + argc, [&](char *a) { return !strcmp(a, t.name); })) continue;
        int f = failures;
        long long at = sf::now_ms();
        t.run(s);
        printf("%s: %s (%lld ms)\n", t.name, failures == f ? "ok" : "FAILED", sf::now_ms() - at);
    }
    EQ(leftovers(), 0);
    printf("SFSHARE %s: %d checks, %d failed\n", failures ? "FAILED" : "OK", checks, failures);
    return failures != 0;
}
