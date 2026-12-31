// SPDX-License-Identifier: GPL-3.0-only
// Moves dragged files between Haiku and the Mac over the emulator's private WebDAV folders (src/drop.c): a drop from the
// Mac waits in /_drop/<batch>/, and files dragged to the Mac go into /_out/<id>/. Works without any shared folder.
// Nothing of Haiku's own API in here, so tests/sfshare/check_sfdrop.cpp can drive it.
#pragma once
#include "sfshare_dav.h"

#include <dirent.h>

namespace sf {

inline bool plain_name(const string &n) { return !n.empty() && n != "." && n != ".." && n.find('/') == string::npos && n.size() < 256; }

inline void remove_tree(const string &path) { // links are removed, never followed
    struct stat st;
    if (lstat(path.c_str(), &st)) return;
    if (S_ISDIR(st.st_mode)) {
        std::vector<string> names;
        if (DIR *d = opendir(path.c_str())) {
            while (struct dirent *e = readdir(d))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names.push_back(e->d_name);
            closedir(d);
        }
        for (const string &n : names) remove_tree(path + "/" + n);
        rmdir(path.c_str());
    } else
        unlink(path.c_str());
}

// A number for the state of everything below path: another one means that something was changed, added or removed.
inline uint64_t tree_stamp(const string &path, uint64_t h = 14695981039346656037u, int depth = 0) {
    struct stat st;
    memset(&st, 0, sizeof st);
    lstat(path.c_str(), &st);
    auto mix = [&](const void *p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ ((const unsigned char *)p)[i]) * 1099511628211u; };
#ifdef __APPLE__
    long long v[] = {(long long)st.st_mode, (long long)st.st_ino, (long long)st.st_size, (long long)st.st_mtime, (long long)st.st_mtimespec.tv_nsec};
#else
    long long v[] = {(long long)st.st_mode, (long long)st.st_ino, (long long)st.st_size, (long long)st.st_mtime, (long long)st.st_mtim.tv_nsec};
#endif
    mix(path.c_str(), path.size() + 1), mix(v, sizeof v);
    if (!S_ISDIR(st.st_mode) || depth > 64) return h;
    std::vector<string> names;
    if (DIR *d = opendir(path.c_str())) {
        while (struct dirent *e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (const string &n : names) h = tree_stamp(path + "/" + n, h, depth + 1);
    return h;
}

// Moves from into dir as name, or "name 2.ext", "name 3.ext"... when that is taken. Never replaces anything.
inline int place_unique(const string &from, const string &dir, const string &name, string &placed) {
    size_t dot = name.rfind('.');
    if (dot == 0 || dot == string::npos) dot = name.size();
    for (int i = 1; i < 1000; i++) {
        string number = i == 1 ? "" : " " + std::to_string(i), ext = name.substr(dot);
        if (ext.size() > 32) ext.clear(), dot = name.size(); // not an extension
        size_t stem = std::min(dot, 255 - ext.size() - number.size());
        while (stem < dot && stem && (name[stem] & 0xc0) == 0x80) stem--; // whole characters
        placed = dir + "/" + name.substr(0, stem) + number + ext;
        struct stat st;
        if (!lstat(placed.c_str(), &st)) continue;
        if (errno != ENOENT) return fail(errno);
        return rename(from.c_str(), placed.c_str()) ? fail(errno) : 0;
    }
    return fail(EEXIST);
}

class Courier {
public:
    explicit Courier(const Options &o) : opt(o), http(opt) { opt.stop = &stop; }
    std::atomic<bool> stop{false};
    string problem; // the item that failed, for the message

    // Copies the item at url (decoded, under /_drop) to local, which must not exist. Leaves nothing behind on failure.
    int fetch(const string &url, const string &local) {
        int left = 100000;
        int r = fetch(url, local, 0, left);
        if (r) remove_tree(local);
        return r;
    }

    // What the Mac needs to know before the files move: a line per item, with D or F first if kinds. Fails for what cannot go.
    int describe(const std::vector<string> &paths, string &lines, bool kinds = true) {
        std::set<string> seen;
        lines.clear();
        if (paths.empty() || paths.size() > 512) return fail(E2BIG);
        for (const string &p : paths) {
            string name = leaf_of(p), low = name;
            problem = name;
            for (char &c : low) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            struct stat st;
            if (lstat(p.c_str(), &st)) return fail(errno);
            if (!sendable(name, st) || !seen.insert(low).second) return fail(EINVAL);
            lines += string("\n") + (!kinds ? "" : S_ISDIR(st.st_mode) ? "D" : "F") + name;
        }
        return lines.size() < 65000 ? 0 : fail(E2BIG);
    }

    int send(const string &id, const std::vector<string> &paths) {
        string top = "/_out/" + id;
        problem.clear();
        int r = make(top);
        for (size_t i = 0; !r && i < paths.size(); i++) r = send(paths[i], top, 0);
        return r;
    }

private:
    Options opt;
    Http http;

    // Names the Mac refuses (src/guest.c), and links and devices, which have no counterpart there.
    static bool sendable(const string &name, const struct stat &st) {
        if (!plain_name(name) || name.find_first_of(":\\") != string::npos) return false;
        for (unsigned char c : name) if (c < 32) return false;
        return S_ISDIR(st.st_mode) || S_ISREG(st.st_mode);
    }
    int made(Request &rq) {
        Reply rp;
        int r = http.run(rq, rp, nullptr);
        return r ? r : rp.code == 201 ? 0 : rp.code == 507 ? fail(ENOSPC) : fail(EIO);
    }
    int make(const string &url) {
        Request rq;
        rq.method = "MKCOL", rq.path = url;
        return made(rq);
    }
    int send(const string &path, const string &into, int depth) {
        struct stat st;
        string name = leaf_of(path), url = into + "/" + name;
        problem = name;
        if (stop) return fail(EINTR);
        if (depth > 64) return fail(ELOOP);
        if (lstat(path.c_str(), &st)) return fail(errno);
        if (!sendable(name, st)) return fail(EINVAL);
        if (S_ISDIR(st.st_mode)) {
            int r = make(url);
            DIR *d = r ? nullptr : opendir(path.c_str());
            if (!r && !d) return fail(errno);
            std::vector<string> names;
            while (d) {
                errno = 0;
                struct dirent *e = readdir(d);
                if (!e) { r = errno ? fail(errno) : 0; break; }
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names.push_back(e->d_name);
            }
            if (d) closedir(d);
            for (size_t i = 0; !r && i < names.size(); i++) r = send(path + "/" + names[i], url, depth + 1);
            return r;
        }
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return fail(errno);
        int r = fstat(fd, &st) ? fail(errno) : S_ISREG(st.st_mode) ? 0 : fail(EINVAL);
        if (!r) {
            Request rq;
            rq.method = "PUT", rq.path = url, rq.headers = "If-None-Match: *\r\n";
            rq.body_fd = fd, rq.body_len = st.st_size, rq.bulk = true;
            r = made(rq);
        }
        close(fd);
        return r;
    }
    int fetch(const string &url, const string &local, int depth, int &left) {
        problem = leaf_of(url);
        if (stop) return fail(EINTR);
        if (depth > 64 || --left < 0) return fail(E2BIG);
        string x;
        Sink sink;
        sink.mem = &x;
        Request rq;
        Reply rp;
        rq.method = "PROPFIND", rq.path = url, rq.headers = "Depth: 1\r\n", rq.safe = true;
        int r = http.run(rq, rp, &sink);
        if (r) return r;
        if (rp.code != 207 || x.find("</D:multistatus>") == string::npos) return fail(EIO);
        static const char open_[] = "<D:response>", shut[] = "</D:response>";
        bool dir = false, first = true;
        std::vector<string> names;
        for (size_t a = 0; (a = x.find(open_, a)) != string::npos; first = false) {
            size_t b = x.find(shut, a), h = x.find("<D:href>", a), e = x.find("</D:href>", a);
            if (b == string::npos || h == string::npos || e == string::npos || e > b || h > e) return fail(EPROTO);
            string href;
            if (!decode(unescape_xml(x.substr(h + 8, e - h - 8)), href)) return fail(EPROTO);
            while (href.size() > 1 && href.back() == '/') href.pop_back();
            if (first) dir = x.substr(a, b - a).find("<D:collection/>") != string::npos;
            else if (string n = leaf_of(href); plain_name(n)) names.push_back(n);
            else return fail(EPROTO);
            a = b;
        }
        if (first) return fail(EPROTO);
        if (dir) {
            if (mkdir(local.c_str(), 0755)) return fail(errno);
            for (const string &n : names)
                if ((r = fetch(url + "/" + n, local + "/" + n, depth + 1, left))) return r;
            return 0;
        }
        int fd = ::open(local.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0) return fail(errno);
        Sink file;
        file.fd = fd;
        Request get;
        get.method = "GET", get.path = url, get.safe = true, get.bulk = true;
        r = http.run(get, rp, &file);
        if (!r && rp.code != 200) r = fail(EIO);
        if (close(fd) && !r) r = fail(errno);
        return r;
    }
};

} // namespace sf
