// SPDX-License-Identifier: GPL-3.0-only
// Superfast Linux guest tools. Only the supervisor opens devices and sets time.
// The COM2 parser and desktop helpers run as the selected desktop user.
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <sys/file.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

// Standalone copy of the wire constants. check_sfagent exercises both endpoints.
enum { CLIP = 1, DROP = 2, DONE = 3, SHARE = 4, POS = 8, SIZE = 10, CLIPIMG = 11, CLIPFILES = 12, FILES = 13, DRAG = 14, READY = 15, FAILED = 16, IMGSHARE = 17, OPEN = 19,
       LIMIT = 1 << 20, IMGMAX = 32 << 20 }; // IMGMAX: GUEST_CLIPIMG_MAX in src/guest.h
static unsigned char tx[IMGMAX + 4096]; // room for one image and the small frames around it; untouched pages cost nothing
static size_t sent, queued;

static int frame_bin(int type, const void *data, size_t n, size_t cap) {
    if (n > cap || queued + n + 5 > sizeof tx)
        return 0;
    for (int i = 0; i < 4; ++i)
        tx[queued++] = n >> (8 * i);
    tx[queued++] = type;
    memcpy(tx + queued, data, n);
    queued += n;
    return 1;
}
static void frame(int type, const char *text) { frame_bin(type, text, strlen(text), LIMIT); }

static int pair(const char *s, int *x, int *y) {
    size_t n = strspn(s, "0123456789");
    if (!n || n > 5 || s[n] != ' ')
        return 0;
    const char *second = s + n + 1;
    n = strspn(second, "0123456789");
    if (!n || n > 5 || second[n])
        return 0;
    *x = atoi(s);
    *y = atoi(second);
    return *x <= 65535 && *y <= 65535;
}

// One plain path component: no slash, control character, "." or "..".
static int plain(const char *n, size_t len) {
    if (!len || len > 255 || (len == 1 && n[0] == '.') || (len == 2 && n[0] == '.' && n[1] == '.'))
        return 0;
    for (size_t i = 0; i < len; ++i)
        if (n[i] == '/' || (unsigned char)n[i] < 0x20 || n[i] == 0x7f)
            return 0;
    return 1;
}

// A staged batch from the Mac: type 2 (a drop) is "x y\nID\nnames", type 12 (a file copy) is "ID\nnames". The ID is
// "b" and six letters or digits (mkdtemp in src/drop.c), the names one per line. Returns the ID's start, or NULL.
static const char *batch(int type, const char *s) {
    if (type == DROP && !(s = strchr(s, '\n')))
        return NULL;
    s += type == DROP;
    static const char an[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    if (s[0] != 'b' || strspn(s + 1, an) < 6 || s[7] != '\n')
        return NULL;
    for (const char *n = s + 8;;) {
        size_t len = strcspn(n, "\n");
        if (!plain(n, len))
            return NULL;
        if (!n[len] || (n[len] == '\n' && !n[len + 1]))
            return s;
        n += len + 1;
    }
}
static int url_put(char *dst, size_t cap, const char *seg) { // appends "/" and the percent-encoded segment; -1 if it won't fit
    size_t n = strlen(dst);
    if (n + 1 < cap)
        dst[n++] = '/';
    const unsigned char *p = (const unsigned char *)seg;
    for (; *p && n + 4 < cap; ++p)
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || strchr("-._~", *p))
            dst[n++] = (char)*p;
        else
            n += (size_t)sprintf(dst + n, "%%%02X", *p);
    dst[n] = 0;
    return *p ? -1 : 0;
}
static void href_decode(char *s) { // XML entities, then %XX, in place
    static const struct { const char *e; char c; } ent[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'},
                                                            {"&quot;", '"'}, {"&apos;", '\''}};
    char *w = s;
    for (char *r = s; *r;) {
        int done = 0;
        for (size_t i = 0; i < sizeof ent / sizeof *ent && !done; ++i)
            if (!strncmp(r, ent[i].e, strlen(ent[i].e)))
                *w++ = ent[i].c, r += strlen(ent[i].e), done = 1;
        if (!done)
            *w++ = *r++;
    }
    *w = 0;
    w = s;
    for (char *r = s; *r;) {
        static const char hex[] = "0123456789abcdef";
        const char *h1 = r[0] == '%' && r[1] ? strchr(hex, tolower((unsigned char)r[1])) : NULL;
        const char *h2 = h1 && r[2] ? strchr(hex, tolower((unsigned char)r[2])) : NULL;
        int v = h2 ? (int)(h1 - hex) * 16 + (int)(h2 - hex) : 0;
        if (v)
            *w++ = (char)v, r += 3;
        else
            *w++ = *r++;
    }
    *w = 0;
}

static unsigned long long fnv(const unsigned char *p, size_t n) {
    unsigned long long h = 1469598103934665603ULL;
    while (n--)
        h = (h ^ *p++) * 1099511628211ULL;
    return h;
}
// The files a file manager put on the clipboard, as local paths in place, a line each: s is x-special/gnome-copied-files
// ("copy" or "cut", then URIs) or text/uri-list. Returns how many, or 0 if anything in it is not a local file.
static int uri_paths(char *s) {
    char *w = s;
    int count = 0;
    for (char *l = s, *next; l; l = next) {
        if ((next = strchr(l, '\n')))
            *next++ = 0;
        l[strcspn(l, "\r")] = 0;
        if (!*l || *l == '#' || (l == s && (!strcmp(l, "copy") || !strcmp(l, "cut"))))
            continue;
        if (strncmp(l, "file:///", 8))
            return 0;
        for (l += 7; *l; ++l) {
            unsigned v = 0;
            int n = 0;
            if (*l == '%' && (!isxdigit((unsigned char)l[1]) || sscanf(l + 1, "%2x%n", &v, &n) != 1 || n != 2 || v < 32))
                return 0;
            *w++ = n ? (char)v : *l;
            l += n;
        }
        if (w[-1] == '/')
            return 0; // no name to give it
        *w++ = '\n', ++count;
    }
    *w = 0;
    return count;
}
// The message that offers them to the Mac: the batch's ID, then a name per line. 0 if the Mac could not hold one
// (src/guest.c), or two would be the same there. For a drag each name has a D (folder) or F before it.
static int offer(const char *id, const char *paths, char *out, size_t cap, int drag) {
    size_t n = (size_t)snprintf(out, cap, "%s", id);
    int count = 0;
    for (const char *l = paths; *l; l += strcspn(l, "\n") + 1) {
        size_t len = strcspn(l, "\n");
        const char *name = l + len;
        while (name > l && name[-1] != '/')
            --name;
        len = (size_t)(l + len - name);
        if (!plain(name, len) || memchr(name, ':', len) || memchr(name, '\\', len) || ++count > 512 || n + len + 3 > cap)
            return 0;
        for (const char *o = strchr(out, '\n'); o; o = strchr(o + 1, '\n'))
            if (strcspn(o + 1 + drag, "\n") == len && !strncasecmp(o + 1 + drag, name, len))
                return 0;
        out[n++] = '\n';
        if (drag) {
            char path[4096];
            struct stat st;
            if (snprintf(path, sizeof path, "%.*s", (int)strcspn(l, "\n"), l) >= (int)sizeof path || lstat(path, &st) ||
                !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
                return 0; // a link has no counterpart on the Mac
            out[n++] = S_ISDIR(st.st_mode) ? 'D' : 'F';
        }
        memcpy(out + n, name, len);
        out[n += len] = 0;
    }
    return count;
}

static void files(int clip, const char *b); // copies the batch in the background, then answers DONE

static void receive(int type, const char *s);
#ifndef SFAGENT_TEST
static void share_shown(void);
static void drag_out(const char *id);
static void folder_changed(const char *path);
#endif
static void (*dispatch)(int type, const char *s) = receive; // the agent's reader thread hands all but positions to run()
static void feed(const unsigned char *p, size_t n) {
    static unsigned char hdr[5];
    static char data[LIMIT + 1];
    static uint32_t h, len, got;
    while (n) {
        if (h < 5) {
            hdr[h++] = *p++;
            --n;
            if (h < 5)
                continue;
            len = hdr[0] | hdr[1] << 8 | hdr[2] << 16 | (uint32_t)hdr[3] << 24;
            got = 0;
        }
        size_t take = len - got;
        if (take > n)
            take = n;
        if (len <= LIMIT)
            memcpy(data + got, p, take);
        p += take;
        n -= take;
        got += take;
        if (got == len) {
            h = 0;
            if (len <= LIMIT && !memchr(data, 0, len)) {
                data[len] = 0;
                dispatch(hdr[4], data);
            }
        }
    }
}

static int tablet = -1, requests;
#ifndef SFAGENT_TEST
#include <arpa/inet.h>
#include <ftw.h>
#include <grp.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <linux/rtc.h>
#include <linux/uinput.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int new_tablet(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct uinput_user_dev d = {
        .name = "Superfast absolute pointer",
        .id = {.bustype = BUS_VIRTUAL, .vendor = 0x5346, .product = 1, .version = 1},
        .absmax = {[ABS_X] = 65535, [ABS_Y] = 65535}
    };
    // Buttons and wheel still arrive over PS/2. BTN_LEFT identifies a mouse.
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) || ioctl(fd, UI_SET_KEYBIT, BTN_LEFT) ||
        ioctl(fd, UI_SET_EVBIT, EV_ABS) || ioctl(fd, UI_SET_ABSBIT, ABS_X) ||
        ioctl(fd, UI_SET_ABSBIT, ABS_Y) || write(fd, &d, sizeof d) != sizeof d ||
        ioctl(fd, UI_DEV_CREATE)) {
        close(fd);
        return -1;
    }
    return fd;
}

static void place(int x, int y) {
    struct input_event e[] = {
        {.type = EV_ABS, .code = ABS_X, .value = x},
        {.type = EV_ABS, .code = ABS_Y, .value = y},
        {.type = EV_SYN, .code = SYN_REPORT}
    };
    int t = __atomic_load_n(&tablet, __ATOMIC_ACQUIRE);
    if (write(t, e, sizeof e) != sizeof e) { // on the reader thread: no stdio, which a fork could catch locked
        static const char m[] = "sfagent: absolute pointer: write failed\n";
        if (write(2, m, sizeof m - 1) < 0) {}
        __atomic_store_n(&tablet, -1, __ATOMIC_RELEASE);
        close(t);
    }
}

#endif

static const char *copy, *paste;
static const char *copyfiles; // command that puts a file list (stdin) on the clipboard, or NULL
// Images: copyimg puts a PNG (stdin) on the clipboard, pasteimg reads one, targets lists the clipboard's types.
static const char *copyimg, *pasteimg, *targets;
static unsigned long long last_img; // hash of the last image sent to the Mac, or found to be the Mac's own
static int donefd = -1, donerd = -1; // a file worker writes "ID\n" when it is finished with the staged batch
static const char *pastefiles; // format of the command that reads the clipboard's files, given their type
static int files_on; // the Mac takes copied files
static char last[LIMIT + 1], sample[LIMIT + 1];
static int resize, pasted, px = -1, py, width, height, applied_w, applied_h;

static void receive(int type, const char *s) {
    if (type == CLIP && copy) {
        FILE *f = popen(copy, "w");
        if (!f)
            return;
        size_t n = strlen(s);
        int ok = fwrite(s, 1, n, f) == n && !fflush(f);
        if (!pclose(f) && ok)
            strcpy(last, s);
        pasted = 1; // xclip's background owner may not hold the selection yet: the next read waits
    } else if (type == DROP || type == CLIPFILES || (type == IMGSHARE && copyimg)) {
        const char *b = batch(type, s);
        if (b)
            files(type == IMGSHARE ? 2 : type == CLIPFILES, b);
    } else if (type == OPEN && s[0] == 1) {
#ifndef SFAGENT_TEST
        folder_changed(s + 1);
#endif
    } else if (type == DRAG) {
#ifndef SFAGENT_TEST
        drag_out(s);
#endif
    } else if (type == FILES) {
        files_on = !strcmp(s, "1");
    } else if (type == SHARE && !strcmp(s, "1")) {
        if (write(requests, "M", 1) < 0 && errno != EAGAIN)
            perror("sfagent: share request");
#ifndef SFAGENT_TEST
        share_shown();
#endif
    } else if ((type == POS && __atomic_load_n(&tablet, __ATOMIC_ACQUIRE) >= 0) || (type == SIZE && resize)) {
        int x, y;
        if (!pair(s, &x, &y))
            return;
        if (type == POS)
            px = x, py = y;
        else if (x >= 800 && x <= 4096 && y >= 600 && y <= 2304)
            width = x, height = y;
    }
}

// Is h the Mac's own image, which a paste worker put on the clipboard? 1 yes, 0 no, -1 a worker is busy (it holds
// the lock while it replaces the cached image: wait rather than send back what may be an older copy).
static int mac_img(unsigned long long h) {
    const char *home = getenv("HOME");
    char dir[4096], lockpath[4200];
    snprintf(dir, sizeof dir, "%s/.cache/superfast-paste", home ? home : "/tmp");
    snprintf(lockpath, sizeof lockpath, "%s/.lock", dir);
    int lock = open(lockpath, O_RDONLY | O_CLOEXEC);
    if (lock < 0)
        return 0; // no worker has run: nothing from the Mac
    if (flock(lock, LOCK_SH | LOCK_NB)) {
        close(lock);
        return -1;
    }
    DIR *d = opendir(dir);
    int same = 0;
    for (struct dirent *e; !same && d && (e = readdir(d));) {
        if (e->d_name[0] != 'b' || strlen(e->d_name) != 7)
            continue;
        char path[4200];
        snprintf(path, sizeof path, "%s/%s/image.png", dir, e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        static unsigned char buf[1 << 16];
        unsigned long long k = 1469598103934665603ULL;
        for (size_t n; (n = fread(buf, 1, sizeof buf, f));)
            for (size_t i = 0; i < n; i++)
                k = (k ^ buf[i]) * 1099511628211ULL;
        same = !ferror(f) && k == h;
        fclose(f);
    }
    if (d)
        closedir(d);
    close(lock); // releases the shared lock
    return same;
}
// What the guest's clipboard offers, from targets.
enum { HAS_PNG = 1, HAS_TEXT = 2, HAS_GNOME_FILES = 4, HAS_URIS = 8, HAS_FILES = 12 };
static int offered(void) { // -1 if it cannot be told
    FILE *f = targets ? popen(targets, "r") : NULL;
    if (!f)
        return -1;
    char list[8192];
    size_t n = fread(list, 1, sizeof list - 1, f);
    int failed = ferror(f) || n == sizeof list - 1, has = 0;
    if (pclose(f) || failed)
        return -1;
    list[n] = 0;
    for (char *t = strtok(list, "\n"); t; t = strtok(NULL, "\n"))
        has |= !strcmp(t, "image/png") ? HAS_PNG
             : !strcmp(t, "UTF8_STRING") || !strncmp(t, "text/plain", 10) || !strcmp(t, "STRING") ? HAS_TEXT
             : !strcmp(t, "x-special/gnome-copied-files") ? HAS_GNOME_FILES
             : !strcmp(t, "text/uri-list") ? HAS_URIS : 0;
    return has;
}
static void clipboard_files(int has);
// Files copied in the guest go to the Mac, else an image (a screenshot, "Copy Image"), as PNG. An image only when the
// clipboard has no text: text wins, as it does in clipboard(). Anything else forgets the last image, so the same image
// copied again later is sent again.
static void clipboard_rich(void) {
    int has = offered();
    if (has > 0 && !(has & HAS_TEXT)) // the text is gone from the clipboard: the same text copied again is a new copy
        *last = 0;
    clipboard_files(has);
    if (has < 0 || (has & (HAS_PNG | HAS_TEXT | HAS_FILES)) != HAS_PNG || !pasteimg) {
        last_img = 0;
        return;
    }
    FILE *f;
    f = popen(pasteimg, "r");
    if (!f)
        return;
    unsigned char *img = malloc(IMGMAX + 1);
    size_t got = 0;
    if (img)
        for (size_t r; got <= IMGMAX && (r = fread(img + got, 1, IMGMAX + 1 - got, f));)
            got += r;
    int bad = ferror(f);
    bad |= pclose(f) != 0 || !img || got > IMGMAX || got < 8 || memcmp(img, "\x89PNG\r\n\x1a\n", 8);
    unsigned long long h = bad ? 0 : fnv(img, got);
    if (!bad && h != last_img) {
        int mine = mac_img(h);
        if (mine > 0)
            last_img = h; // the Mac's own image
        else if (!mine && frame_bin(CLIPIMG, img, got, IMGMAX))
            last_img = h;
    }
    free(img);
}

static void clipboard(void) {
    FILE *f = popen(paste, "r");
    if (!f)
        return;
    size_t n = fread(sample, 1, sizeof sample, f);
    int ok = !ferror(f) && n <= LIMIT && !memchr(sample, 0, n);
    if (pclose(f) || !ok)
        return;
    sample[n] = 0;
    // GNOME also offers a file copy (ours from the Mac, or one made in Files) as this text: it is not text to send.
    if (!strncmp(sample, "copy\nfile://", 12) || !strncmp(sample, "cut\nfile://", 11)) {
        *last = 0;
        return;
    }
    if (strcmp(sample, last)) {
        int has = offered();
        if (has < 0 || !(has & HAS_FILES)) // a file manager also offers its files' paths as text: the files go instead
            frame(CLIP, sample);
        strcpy(last, sample);
    }
}

#ifndef SFAGENT_TEST
static long long now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

// xclip -in leaves a child that serves the selection: its output must not reach the agent's journal.
#define XCOPY "timeout 5 xclip -selection clipboard -in -target UTF8_STRING >/dev/null 2>&1"
#define XPASTE "timeout 3 xclip -selection clipboard -out -target UTF8_STRING 2>/dev/null"
// GNOME Files and most X11 file managers paste "copy" then file:// URIs from this target.
#define XFILES "timeout 5 xclip -selection clipboard -in -target x-special/gnome-copied-files >/dev/null 2>&1"
#define XIMGIN "timeout 5 xclip -selection clipboard -in -target image/png >/dev/null 2>&1"
#define XIMGOUT "timeout 5 xclip -selection clipboard -out -target image/png 2>/dev/null"
#define XFILESOUT "timeout 3 xclip -selection clipboard -out -target %s 2>/dev/null"
#define XTARGETS "timeout 3 xclip -selection clipboard -out -target TARGETS 2>/dev/null"

// Does the X server in DISPLAY answer? An empty clipboard (xclip exits 1) is fine; "Can't open display", a timeout
// (124) or any other failure is not.
static int answers(void) {
    FILE *f = popen("timeout 3 xclip -selection clipboard -out -target TARGETS 2>&1 >/dev/null", "r");
    if (!f)
        return 0;
    char err[512];
    size_t n = fread(err, 1, sizeof err - 1, f);
    err[n] = 0;
    int rc = pclose(f);
    return WIFEXITED(rc) && WEXITSTATUS(rc) <= 1 && !strstr(err, "open display");
}

// GNOME's Xwayland for this user: the session's DISPLAY if it answers, else the first X socket this user owns that
// answers (GDM's greeter may hold :0, a crashed session may leave a dead socket). Leaves DISPLAY unset if none does.
static int xwayland(void) {
    if (getenv("DISPLAY") && *getenv("DISPLAY") && answers())
        return 1;
    unsetenv("DISPLAY");
    if (!getenv("XAUTHORITY"))
        return 0;
    for (int n = 0; n < 10; ++n) {
        char path[32];
        struct stat st;
        snprintf(path, sizeof path, "/tmp/.X11-unix/X%d", n);
        if (lstat(path, &st) || !S_ISSOCK(st.st_mode) || st.st_uid != getuid())
            continue;
        snprintf(path, sizeof path, ":%d", n);
        setenv("DISPLAY", path, 1);
        if (answers())
            return 1;
    }
    unsetenv("DISPLAY");
    return 0;
}

static void session(void);
static void desktop(void) {
    unsetenv("DISPLAY");
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("XAUTHORITY");
    copy = paste = copyfiles = copyimg = pasteimg = targets = NULL;
    resize = 0;
    session();
    if (getenv("WAYLAND_DISPLAY")) {
        // wlr-randr covers wlroots; GNOME (mutter) answers on the DisplayConfig bus name.
        int mutter = !system("timeout 3 gdbus introspect --session --dest org.gnome.Mutter.DisplayConfig "
                             "--object-path /org/gnome/Mutter/DisplayConfig >/dev/null 2>&1");
        resize = mutter || !system("command -v wlr-randr >/dev/null || (command -v kscreen-doctor && command -v python3) >/dev/null");
        // GNOME refuses wl-copy and wl-paste from a program without a focused window ("This seat has no keyboard"),
        // while it bridges its Xwayland's X11 clipboard both ways. Other compositors keep wl-copy (data-control).
        if (mutter && !system("command -v xclip >/dev/null") && xwayland()) {
            copy = XCOPY;
            paste = XPASTE;
            copyfiles = XFILES;
            copyimg = XIMGIN, pasteimg = XIMGOUT, targets = XTARGETS, pastefiles = XFILESOUT;
        } else if (!system("command -v wl-copy >/dev/null && command -v wl-paste >/dev/null")) {
            copy = "timeout 3 wl-copy --type 'text/plain;charset=utf-8' >/dev/null 2>&1";
            copyfiles = "sed 1d | timeout 3 wl-copy --type text/uri-list >/dev/null 2>&1"; // URIs without "copy"
            paste = "timeout 3 wl-paste --no-newline --type text 2>/dev/null";
            copyimg = "timeout 5 wl-copy --type image/png >/dev/null 2>&1";
            pasteimg = "timeout 5 wl-paste --no-newline --type image/png 2>/dev/null";
            pastefiles = "timeout 3 wl-paste --no-newline --type %s 2>/dev/null";
            targets = "timeout 3 wl-paste --list-types 2>/dev/null";
        }
    } else if (getenv("DISPLAY")) {
        resize = !system("command -v xrandr >/dev/null");
        if (!system("command -v xclip >/dev/null")) {
            copy = XCOPY;
            paste = XPASTE;
            copyfiles = XFILES;
            copyimg = XIMGIN, pasteimg = XIMGOUT, targets = XTARGETS, pastefiles = XFILESOUT;
        }
    }
}

// ---- Files from the Mac: drops (type 2) go to the Desktop, file copies (type 12) onto the clipboard ----
// The display's EDID carries the window's size and Linux rereads it on each probe, but nothing tells the desktop to
// probe. A synthetic "change" uevent with HOTPLUG=1 on each DRM card does what a monitor replug would: mutter (and
// Xorg) reread the modes, so the exact size is there for sfresize. The files are root's, so the root supervisor does
// it on a "D" request, opening them fresh each time (the card can change at boot, when bochs replaces simpledrm).
static void drm_reprobe(void) {
    static const char ev[] = "change 5346a000-0000-4000-8000-000000000001 HOTPLUG=1";
    DIR *d = opendir("/sys/class/drm");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *n = e->d_name + 4;
        if (strncmp(e->d_name, "card", 4) || !*n || strspn(n, "0123456789") != strlen(n) || strlen(n) > 3)
            continue;
        char path[64];
        snprintf(path, sizeof path, "/sys/class/drm/%s/uevent", e->d_name);
        int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0)
            continue;
        if (pwrite(fd, ev, sizeof ev - 1, 0) < 0)
            fprintf(stderr, "sfagent: %s: %s\n", path, strerror(errno));
        close(fd);
    }
    if (d)
        closedir(d);
}

// The emulator stages each batch at http://10.0.2.2/_drop/<ID>/ (read-only WebDAV, served even with no shared folder).
// A detached worker fetches it with GET and PROPFIND, so a big copy never stalls the pointer or the clipboard.

typedef struct {
    int fd, len, pos;
    char buf[65536];
} Conn;
static int conn_byte(Conn *c) {
    if (c->pos == c->len) {
        ssize_t n = read(c->fd, c->buf, sizeof c->buf);
        if (n <= 0)
            return -1;
        c->len = (int)n, c->pos = 0;
    }
    return (unsigned char)c->buf[c->pos++];
}
static int conn_line(Conn *c, char *line, size_t cap) { // one header or chunk-size line without its CRLF
    size_t n = 0;
    for (;;) {
        int ch = conn_byte(c);
        if (ch < 0)
            return -1;
        if (ch == '\n')
            break;
        if (n + 1 >= cap)
            return -1; // no header or chunk line is this long
        line[n++] = (char)ch;
    }
    while (n && line[n - 1] == '\r')
        --n;
    line[n] = 0;
    return (int)n;
}
// Body bytes to out (a file) or into *mem (at most cap bytes). Returns 0 when complete.
static int sink(const char *p, size_t n, int out, char **mem, size_t *mlen, size_t cap) {
    if (out >= 0) {
        while (n) {
            ssize_t w = write(out, p, n);
            if (w <= 0)
                return -1;
            p += w, n -= (size_t)w;
        }
        return 0;
    }
    if (*mlen + n > cap)
        return -1;
    char *m = realloc(*mem, *mlen + n + 1);
    if (!m)
        return -1;
    memcpy(m + *mlen, p, n);
    *mlen += n, m[*mlen] = 0, *mem = m;
    return 0;
}
static int body_run(Conn *c, long long len, int out, char **mem, size_t *mlen, size_t cap) { // len -1: until close
    while (len) {
        if (c->pos == c->len) {
            ssize_t n = read(c->fd, c->buf, sizeof c->buf);
            if (n < 0)
                return -1;
            if (!n)
                return len < 0 ? 0 : -1;
            c->len = (int)n, c->pos = 0;
        }
        size_t take = (size_t)(c->len - c->pos);
        if (len >= 0 && (long long)take > len)
            take = (size_t)len;
        if (sink(c->buf + c->pos, take, out, mem, mlen, cap))
            return -1;
        c->pos += (int)take;
        if (len > 0)
            len -= (long long)take;
    }
    return 0;
}
static int send_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w, n -= (size_t)w;
    }
    return 0;
}
// One request with Connection: close, and inlen bytes of in as its body. Returns the HTTP status, or -1.
static int http(const char *method, const char *path, const char *headers, int in, long long inlen, int out, char **mem, size_t *mlen) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(80)};
    struct timeval tv = {60, 0};
    inet_pton(AF_INET, "10.0.2.2", &a.sin_addr);
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char req[8192];
    int n = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 10.0.2.2\r\nConnection: close\r\n%s\r\n", method, path, headers);
    if (n <= 0 || n >= (int)sizeof req || connect(fd, (struct sockaddr *)&a, sizeof a) || send_all(fd, req, (size_t)n)) {
        close(fd);
        return -1;
    }
    static char chunk[1 << 16];
    while (inlen > 0) {
        ssize_t got = read(in, chunk, inlen < (long long)sizeof chunk ? (size_t)inlen : sizeof chunk);
        if (got <= 0 || send_all(fd, chunk, (size_t)got)) { // the file became shorter, or the Mac refused it
            close(fd);
            return -1;
        }
        inlen -= got;
    }
    static Conn c;
    c = (Conn){.fd = fd};
    char line[4096];
    int status = -1, chunked = 0;
    long long len = -1;
    if (conn_line(&c, line, sizeof line) < 0 || sscanf(line, "HTTP/%*d.%*d %d", &status) != 1)
        status = -1;
    int lines = 0, hn;
    while (status > 0 && (hn = conn_line(&c, line, sizeof line)) != 0) {
        if (hn < 0 || ++lines > 100) {
            status = -1;
            break;
        }
        if (!strncasecmp(line, "Content-Length:", 15)) {
            char *e;
            len = strtoll(line + 15, &e, 10);
            while (*e == ' ' || *e == '\t')
                ++e;
            if (len < 0 || *e || e == line + 15)
                status = -1;
        }
        else if (!strncasecmp(line, "Transfer-Encoding:", 18) && strcasestr(line + 18, "chunked"))
            chunked = 1;
    }
    size_t cap = 16u << 20; // listings
    int bad = status < 0 || !strcmp(method, "HEAD");
    if (!bad && chunked) {
        for (;;) {
            if (conn_line(&c, line, sizeof line) < 0) {
                bad = 1;
                break;
            }
            char *e;
            long long k = strtoll(line, &e, 16);
            if (e == line || k < 0 || (*e && *e != ';')) {
                bad = 1;
                break;
            }
            if (!k) { // trailers, then the empty line
                int tn, trailers = 0;
                while ((tn = conn_line(&c, line, sizeof line)) > 0 && ++trailers < 100)
                    ;
                bad = tn < 0;
                break;
            }
            if (body_run(&c, k, out, mem, mlen, cap) || conn_line(&c, line, sizeof line) != 0) {
                bad = 1;
                break;
            }
        }
    } else if (!bad)
        bad = body_run(&c, len, out, mem, mlen, cap);
    close(fd);
    return bad ? -1 : status;
}

static void rm_tree(const char *path);
// Copies url (an item under /_drop) to local, which must not exist. Folders recurse; depth and count are bounded.
// On failure nothing it created is left behind.
static int fetch(const char *url, const char *local, int depth, int *left) {
    if (depth > 64 || --*left < 0)
        return -1;
    char *mem = NULL;
    size_t mlen = 0;
    int st = http("PROPFIND", url, "Depth: 1\r\nContent-Length: 0\r\n", -1, 0, -1, &mem, &mlen);
    char *first = mem ? strstr(mem, "<D:response>") : NULL;
    char *end = first ? strstr(first, "</D:response>") : NULL;
    if (st == 207 && end && memmem(first, (size_t)(end - first), "<D:collection/>", 15)) {
        char *href = malloc(4096), *cu = malloc(8192), *cl = malloc(8192);
        int bad = !href || !cu || !cl || mkdir(local, 0755);
        int made = !bad;
        for (char *r = bad ? NULL : strstr(end, "<D:response>"); r && !bad; r = strstr(r + 1, "<D:response>")) {
            char *h = strstr(r, "<D:href>"), *he = h ? strstr(h, "</D:href>") : NULL;
            if (!he)
                break;
            snprintf(href, 4096, "%.*s", (int)(he - h - 8), h + 8);
            href_decode(href);
            size_t hl = strlen(href);
            while (hl && href[hl - 1] == '/')
                href[--hl] = 0;
            char *name = strrchr(href, '/');
            name = name ? name + 1 : href;
            if (!plain(name, strlen(name)))
                continue;
            snprintf(cu, 8192, "%s", url);
            bad = url_put(cu, 8192, name) || snprintf(cl, 8192, "%s/%s", local, name) >= 8192 ||
                  fetch(cu, cl, depth + 1, left);
        }
        if (bad && made)
            rm_tree(local);
        free(href), free(cu), free(cl), free(mem);
        return bad ? -1 : 0;
    }
    free(mem);
    int out = open(local, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out < 0)
        return -1;
    mem = NULL, mlen = 0;
    st = http("GET", url, "", -1, 0, out, &mem, &mlen);
    if (close(out) || st != 200) {
        unlink(local);
        return -1;
    }
    return 0;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    return remove(path);
}
static void rm_tree(const char *path) { nftw(path, rm_entry, 16, FTW_DEPTH | FTW_PHYS); }

static void desktop_dir(char *dir, size_t cap) { // the user's Desktop, else Downloads, else home
    const char *home = getenv("HOME");
    struct stat st;
    dir[0] = 0;
    FILE *f = popen("xdg-user-dir DESKTOP 2>/dev/null", "r");
    if (f) {
        if (fgets(dir, (int)cap, f))
            dir[strcspn(dir, "\n")] = 0;
        pclose(f);
    }
    if (dir[0] && !stat(dir, &st) && S_ISDIR(st.st_mode) && (!home || strcmp(dir, home)))
        return;
    snprintf(dir, cap, "%s/Downloads", home ? home : "/tmp");
    if (stat(dir, &st) || !S_ISDIR(st.st_mode))
        snprintf(dir, cap, "%s", home ? home : "/tmp");
}

// Moves from into dir under name, adding " 2", " 3"... before the extension when the name is taken.
static int place_unique(const char *from, const char *dir, const char *name) {
    const char *dot = strrchr(name, '.');
    size_t base = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    for (int i = 1; i < 1000; ++i) {
        char to[8192];
        if (i == 1)
            snprintf(to, sizeof to, "%s/%s", dir, name);
        else
            snprintf(to, sizeof to, "%s/%.*s %d%s", dir, (int)base, name, i, name + base);
        if (!renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE))
            return 0;
        if (errno != EEXIST)
            return -1;
    }
    return -1;
}

// A desktop notification through gdbus: Ubuntu's AppArmor profile for notify-send refuses the session bus from inside
// this service's mount namespace ("disconnected path"), while gdbus has no profile. Strings go in GVariant quotes.
static void gv_quote(char *dst, size_t cap, const char *s) {
    size_t n = 0;
    if (cap < 3)
        return;
    dst[n++] = '\'';
    for (; *s && n + 4 < cap; ++s) {
        if (*s == '\'' || *s == '\\')
            dst[n++] = '\\';
        dst[n++] = *s;
    }
    dst[n++] = '\'', dst[n] = 0;
}
static void notify(const char *title, const char *msg) {
    char body[8600];
    gv_quote(body, sizeof body, msg);
    pid_t p = fork();
    if (!p) {
        int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null >= 0)
            dup2(null, 1), dup2(null, 2), close(null);
        execlp("timeout", "timeout", "5", "gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications",
               "--object-path", "/org/freedesktop/Notifications", "--method", "org.freedesktop.Notifications.Notify",
               "'Superfast'", "0", "''", title, body, "[]", "{}", "5000", (char *)NULL);
        _exit(127);
    }
    while (p > 0 && waitpid(p, NULL, 0) < 0 && errno == EINTR)
        ;
}

static void worker(int clip, const char *b) {
    char id[8], dir[4096], stage[4600];
    memcpy(id, b, 7), id[7] = 0;
    const char *names = b + 8, *home = getenv("HOME");
    int lock = -1;
    if (clip) { // one paste worker at a time; only the newest copy is kept, older pastes' files go
        char cache[4096], lockpath[4200];
        snprintf(cache, sizeof cache, "%s/.cache", home ? home : "/tmp");
        snprintf(dir, sizeof dir, "%s/superfast-paste", cache);
        mkdir(cache, 0700);
        mkdir(dir, 0700);
        snprintf(lockpath, sizeof lockpath, "%s/.lock", dir);
        lock = open(lockpath, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (lock < 0 || flock(lock, LOCK_EX)) { // still release the staged copy on the Mac
            char done[8];
            memcpy(done, id, 7), done[7] = '\n';
            while (write(donefd, done, 8) < 0 && errno == EINTR)
                ;
            if (lock >= 0)
                close(lock);
            return;
        }
        DIR *d = opendir(dir);
        for (struct dirent *e; d && (e = readdir(d));)
            if (e->d_name[0] == 'b' && strcmp(e->d_name, id)) {
                char old[4400];
                snprintf(old, sizeof old, "%s/%s", dir, e->d_name);
                rm_tree(old);
            }
        if (d)
            closedir(d);
        snprintf(stage, sizeof stage, "%s/%s", dir, id);
    } else {
        desktop_dir(dir, sizeof dir);
        snprintf(stage, sizeof stage, "%s/.superfast-%s", dir, id);
    }
    int ok = 0, total = 0, left = 100000;
    char *list = NULL;
    size_t llen = 0;
    FILE *uris = open_memstream(&list, &llen);
    if (uris)
        fputs("copy", uris);
    if (!mkdir(stage, 0700)) {
        for (const char *n = names; *n;) {
            size_t len = strcspn(n, "\n");
            char name[256], url[2048] = "/_drop", local[8192];
            snprintf(name, sizeof name, "%.*s", (int)len, n);
            if (clip == 2 && strcmp(name, "image.png")) { // an image batch also has image.bmp, for Windows
                n += len + (n[len] == '\n');
                continue;
            }
            ++total;
            if (!url_put(url, sizeof url, id) && !url_put(url, sizeof url, name) &&
                snprintf(local, sizeof local, "%s/%s", stage, name) < (int)sizeof local &&
                !fetch(url, local, 0, &left)) {
                if (clip == 2) {
                    ++ok;
                } else if (clip) {
                    char u[16384] = "", tmp[8192];
                    int long_uri = 0;
                    snprintf(tmp, sizeof tmp, "%s", local);
                    for (char *t = strtok(tmp, "/"); t; t = strtok(NULL, "/"))
                        long_uri |= url_put(u, sizeof u, t);
                    if (uris && !long_uri) {
                        fprintf(uris, "\nfile://%s", u);
                        ++ok;
                    }
                } else if (!place_unique(local, dir, name))
                    ++ok;
                else
                    rm_tree(local);
            }
            n += len + (n[len] == '\n');
        }
        if (!clip)
            rmdir(stage);
    }
    if (uris)
        fclose(uris);
    char done[8];
    memcpy(done, id, 7), done[7] = '\n';
    while (write(donefd, done, 8) < 0 && errno == EINTR) // the staged copy can go now: everything needed is local
        ;
    if (clip == 2 && ok && copyimg) { // the PNG onto the clipboard, as image/png
        char path[8300];
        snprintf(path, sizeof path, "%s/image.png", stage);
        FILE *in = fopen(path, "rb"), *out = in ? popen(copyimg, "w") : NULL;
        static unsigned char buf[1 << 16];
        for (size_t n; out && (n = fread(buf, 1, sizeof buf, in)) && fwrite(buf, 1, n, out) == n;)
            ;
        if (out)
            pclose(out);
        if (in)
            fclose(in);
    } else if (clip == 1 && ok && copyfiles && list) {
        FILE *f = popen(copyfiles, "w");
        if (f) {
            fwrite(list, 1, llen, f);
            pclose(f);
        }
    } else if (!clip && total) {
        char msg[4200];
        if (ok == total)
            snprintf(msg, sizeof msg, "%d item%s copied to %s", ok, ok == 1 ? "" : "s", dir);
        else
            snprintf(msg, sizeof msg, "%d of %d items copied to %s", ok, total, dir);
        notify("'Files from the Mac'", msg);
    }
    free(list);
    if (lock >= 0)
        close(lock);
}

// 1 in the background worker, which ends with _exit, else 0. A grandchild does the work, so popen's and system's
// children are the only ones to reap here.
static int detach(int keep) {
    pid_t p = fork();
    if (!p) {
        if (fork())
            _exit(0);
        for (int fd = 3; fd < 1024; ++fd)
            if (fd != keep)
                close(fd);
        return 1;
    }
    while (p > 0 && waitpid(p, NULL, 0) < 0 && errno == EINTR)
        ;
    return 0;
}
static void files(int clip, const char *b) {
    if (donefd >= 0 && detach(donefd)) {
        worker(clip, b);
        _exit(0);
    }
}

// ---- Files to the Mac: copied here, uploaded at once to /_out/<ID>/, then offered by name (type 13) ----
static unsigned *newest;     // shared with the workers: the number of the newest copy, which ends the older ones
static int sentfd = -1, sentrd = -1; // a worker writes "+ID\n" when its batch is on the Mac, "-ID\n" when it is not
static char offering[65536]; // the message for the batch on its way
static int upload(const char *path, const char *into, int depth, unsigned mine) {
    struct stat st;
    char url[8192];
    const char *name = strrchr(path, '/') + 1;
    if (__atomic_load_n(newest, __ATOMIC_ACQUIRE) != mine || depth > 64 || strpbrk(name, ":\\") || !plain(name, strlen(name)) ||
        snprintf(url, sizeof url, "%s", into) >= (int)sizeof url || url_put(url, sizeof url, name))
        return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK); // links have no counterpart on the Mac
    if (fd < 0)
        return -1;
    int bad = fstat(fd, &st) != 0 || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode));
    char *mem = NULL;
    size_t mlen = 0;
    if (!bad && S_ISREG(st.st_mode)) {
        char h[96];
        snprintf(h, sizeof h, "If-None-Match: *\r\nContent-Length: %lld\r\n", (long long)st.st_size);
        bad = http("PUT", url, h, fd, st.st_size, -1, &mem, &mlen) != 201;
    } else if (!bad) {
        bad = http("MKCOL", url, "Content-Length: 0\r\n", -1, 0, -1, &mem, &mlen) != 201;
        DIR *d = bad ? NULL : fdopendir(fd);
        if (d)
            fd = -1; // closedir closes it
        bad |= !d;
        for (struct dirent *e; !bad && (errno = 0, e = readdir(d));) {
            char *sub;
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            if (asprintf(&sub, "%s/%s", path, e->d_name) < 0)
                bad = 1;
            else
                bad = upload(sub, url, depth + 1, mine), free(sub);
        }
        bad |= errno != 0 && d;
        if (d)
            closedir(d);
    }
    free(mem);
    if (fd >= 0)
        close(fd);
    return bad ? -1 : 0;
}
static void clipboard_files(int has) {
    static unsigned long long before, sent_hash; // the files at the last look, and those the Mac has
    static int looked;
    char id[9] = "";
    unsigned long long h = 0;
    int first = !looked, count = 0;
    looked = 1;
    if (!newest || !pastefiles || has < 0)
        return;
    char *list = NULL;
    if (has & HAS_FILES) {
        char cmd[160];
        snprintf(cmd, sizeof cmd, pastefiles, has & HAS_GNOME_FILES ? "x-special/gnome-copied-files" : "text/uri-list");
        FILE *f = popen(cmd, "r");
        size_t n = 0;
        if (f && (list = malloc(LIMIT + 1)))
            n = fread(list, 1, LIMIT, f);
        if ((f && pclose(f)) || !list || n == LIMIT) {
            free(list);
            return;
        }
        list[n] = 0;
        count = memchr(list, 0, n) ? 0 : uri_paths(list);
    }
    if (count) {
        h = fnv((unsigned char *)list, strlen(list));
        for (char *l = list, *e; *l; l = e + 1) { // a file that was changed and copied again looks the same but for this
            struct stat st;
            e = strchr(l, '\n');
            *e = 0;
            if (!lstat(l, &st)) {
                long long v[] = {(long long)st.st_ino, (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long long)st.st_mtim.tv_nsec};
                h ^= fnv((unsigned char *)v, sizeof v);
            }
            *e = '\n';
        }
        char cache[4200];
        const char *home = getenv("HOME");
        int n = snprintf(cache, sizeof cache, "%s/.cache/superfast-paste/", home ? home : "/tmp");
        if (h != sent_hash && (first || !strncmp(list, cache, (size_t)n))) { // there before we started, or from the Mac
            __atomic_add_fetch(newest, 1, __ATOMIC_ACQ_REL); // which is newer than a copy still on its way there
            offering[0] = 0, sent_hash = h;
        }
    }
    if (h != sent_hash && (!h || (files_on && h == before))) { // two looks alike: nothing is being written any more
        unsigned mine = __atomic_add_fetch(newest, 1, __ATOMIC_ACQ_REL);
        offering[0] = 0, sent_hash = h;
        unsigned char rnd[4];
        FILE *r = h ? fopen("/dev/urandom", "rb") : NULL;
        if (r && fread(rnd, 1, 4, r) == 4)
            snprintf(id, sizeof id, "%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2], rnd[3]);
        if (r)
            fclose(r);
        if (id[0] && !offer(id, list, offering, sizeof offering, 0))
            offering[0] = 0;
        if (offering[0] && detach(sentfd)) {
            long long start = now();
            char top[32], *mem = NULL, line[11];
            size_t mlen = 0;
            snprintf(top, sizeof top, "/_out/%s", id);
            int bad = http("MKCOL", top, "Content-Length: 0\r\n", -1, 0, -1, &mem, &mlen) != 201;
            for (char *l = strtok(list, "\n"); l && !bad; l = strtok(NULL, "\n"))
                bad = upload(l, top, 0, mine);
            snprintf(line, sizeof line, "%c%s\n", bad ? '-' : '+', id);
            while (write(sentfd, line, 10) < 0 && errno == EINTR)
                ;
            if (!bad && now() - start > 3000)
                notify("'Files to the Mac'", count == 1 ? "1 item can now be pasted on the Mac" : "The copied items can now be pasted on the Mac");
            _exit(0);
        }
    }
    before = h;
    free(list);
}

// ---- Files dragged out of the window ----
// When a drag leaves the window the Mac sends an ID, and nothing when it comes back. The pointer then rests on the edge of
// the screen, where a worker puts four thin invisible X11 windows. As any drop target they are told what is dragged (XDND;
// a Wayland desktop translates for its Xwayland), and they take the drop, so that it does nothing here. libX11 is there
// wherever xclip is, but not its headers: hence dlopen and these few declarations.
typedef struct XDisplay XDisplay;
typedef unsigned long XId;
typedef struct { int type; unsigned long serial; int send_event; XDisplay *display; XId window; } XAny;
typedef struct { XAny any; XId message; int format; long l[5]; } XClient;
typedef struct { int type; unsigned long serial; int send_event; XDisplay *display; XId requestor, selection, target, property, time; } XSelection;
typedef union { XAny any; XClient client; XSelection selection; long pad[24]; } XEv;
typedef struct { void *visual; XId visualid; int screen, depth, class; unsigned long red, green, blue; int colormap_size, bits; } XVisual;
typedef struct {
    XId background_pixmap; unsigned long background_pixel; XId border_pixmap; unsigned long border_pixel;
    int bit_gravity, win_gravity, backing_store; unsigned long backing_planes, backing_pixel; int save_under;
    long event_mask, do_not_propagate_mask; int override_redirect; XId colormap, cursor;
} XAttributes;
static struct { unsigned armed; char list[65536]; } *dragged; // shared with the workers: the newest drag, and its files

static int x_error(XDisplay *d, void *e) { // the program that drags may be gone: not a reason to exit
    (void)d, (void)e;
    return 0;
}
static void edges(const char *id, unsigned mine) {
    void *lib = dlopen("libX11.so.6", RTLD_NOW);
    if (!lib)
        return;
#define X(ret, name, ...) ret (*name)(__VA_ARGS__); *(void **)&name = dlsym(lib, #name); if (!name) return
    X(XDisplay *, XOpenDisplay, const char *);
    X(XId, XDefaultRootWindow, XDisplay *);
    X(int, XDefaultScreen, XDisplay *);
    X(int, XGetGeometry, XDisplay *, XId, XId *, int *, int *, unsigned *, unsigned *, unsigned *, unsigned *);
    X(int, XMatchVisualInfo, XDisplay *, int, int, int, XVisual *);
    X(XId, XCreateColormap, XDisplay *, XId, void *, int);
    X(XId, XCreateWindow, XDisplay *, XId, int, int, unsigned, unsigned, unsigned, int, unsigned, void *, unsigned long, XAttributes *);
    X(XId, XInternAtom, XDisplay *, const char *, int);
    X(int, XChangeProperty, XDisplay *, XId, XId, XId, int, int, const unsigned char *, int);
    X(int, XMapRaised, XDisplay *, XId);
    X(int, XPending, XDisplay *);
    X(int, XFlush, XDisplay *);
    X(int, XConnectionNumber, XDisplay *);
    X(int, XNextEvent, XDisplay *, XEv *);
    X(int, XSendEvent, XDisplay *, XId, int, long, XEv *);
    X(int, XConvertSelection, XDisplay *, XId, XId, XId, XId, XId);
    X(int, XGetWindowProperty, XDisplay *, XId, XId, long, long, int, XId, XId *, int *, unsigned long *, unsigned long *, unsigned char **);
    X(void *, XSetErrorHandler, int (*)(XDisplay *, void *));
#undef X
    XDisplay *d = XOpenDisplay(NULL);
    if (!d)
        return;
    XSetErrorHandler(x_error);
    XId root = XDefaultRootWindow(d), r;
    int x, y;
    unsigned w, h, border, depth;
    XVisual v = {0};
    if (!XGetGeometry(d, root, &r, &x, &y, &w, &h, &border, &depth) || w < 8 || h < 8)
        return;
    int clear = XMatchVisualInfo(d, XDefaultScreen(d), 32, 4 /* TrueColor */, &v); // no composition: a thin black line
    XAttributes a = {.override_redirect = 1, .colormap = clear ? XCreateColormap(d, root, v.visual, 0) : 0};
    unsigned long set = 1 << 1 | 1 << 3 | 1 << 9 | (clear ? 1 << 13 : 0); // background and border pixel, override, colormap
    XId aware = XInternAtom(d, "XdndAware", 0), enter = XInternAtom(d, "XdndEnter", 0), position = XInternAtom(d, "XdndPosition", 0),
        status = XInternAtom(d, "XdndStatus", 0),
        drop = XInternAtom(d, "XdndDrop", 0), finished = XInternAtom(d, "XdndFinished", 0), selection = XInternAtom(d, "XdndSelection", 0),
        copying = XInternAtom(d, "XdndActionCopy", 0), uris = XInternAtom(d, "text/uri-list", 0), here = XInternAtom(d, "SUPERFAST_DRAG", 0);
    int at[4][4] = {{0, 0, w, 3}, {0, h - 3, w, 3}, {0, 0, 3, h}, {w - 3, 0, 3, h}};
    for (int i = 0; i < 4; i++) {
        XId e = XCreateWindow(d, root, at[i][0], at[i][1], at[i][2], at[i][3], 0, clear ? 32 : 0, 1, clear ? v.visual : NULL, set, &a);
        unsigned long version = 5;
        XChangeProperty(d, e, aware, 4 /* XA_ATOM */, 32, 0, (unsigned char *)&version, 1);
        XMapRaised(d, e);
    }
    XFlush(d);
    long long end = now() + 60000, back = 0;
    int asked = 0;
    while (now() < end) {
        if (!back && __atomic_load_n(&dragged->armed, __ATOMIC_ACQUIRE) != mine) { // the drag is back in the window, or it was
            back = now() + 300; // let go outside, and then its drop comes now
            end = end < back ? end : back;
        }
        if (!XPending(d)) {
            struct pollfd f = {XConnectionNumber(d), POLLIN, 0};
            if (poll(&f, 1, 50) > 0 && (f.revents & (POLLERR | POLLHUP)))
                return;
            continue;
        }
        XEv e;
        XNextEvent(d, &e);
        if (e.any.type == 33 && e.client.message == enter && !back && !asked++) { // a position only follows once the pointer moves
            XConvertSelection(d, selection, uris, here, e.client.any.window, 0);
            XFlush(d);
        } else if (e.any.type == 33 && (e.client.message == position || e.client.message == drop)) { // ClientMessage
            int done = e.client.message == drop;
            XEv m = {.client = {.any = {.type = 33, .display = d, .window = (XId)e.client.l[0]}, .message = done ? finished : status, .format = 32,
                                .l = {(long)e.client.any.window, done ? 1 : 3, done ? (long)copying : 0, 0, done ? 0 : (long)copying}}};
            XSendEvent(d, (XId)e.client.l[0], 0, 0, &m);
            XFlush(d);
            if (done)
                end = now() + 300;
        } else if (e.any.type == 31 && e.selection.property) { // SelectionNotify
            XId type;
            int format;
            unsigned long n, more;
            unsigned char *p = NULL;
            char line[11], *list;
            if (XGetWindowProperty(d, e.selection.requestor, here, 0, LIMIT / 4, 1, 0, &type, &format, &n, &more, &p) || !p || format != 8 ||
                more || memchr(p, 0, n) || !(list = strndup((char *)p, n)) || !uri_paths(list) ||
                __atomic_load_n(&dragged->armed, __ATOMIC_ACQUIRE) != mine || !offer(id, list, dragged->list, sizeof dragged->list, 1))
                continue;
            snprintf(line, sizeof line, "=%s\n", id);
            while (write(sentfd, line, 10) < 0 && errno == EINTR)
                ;
            end = now() + 10000; // the drop follows at once
            if (fork())
                continue;
            static unsigned own; // a later copy or drag does not end this upload
            newest = &own;
            char top[32], *mem = NULL;
            size_t mlen = 0;
            snprintf(top, sizeof top, "/_out/%s", id);
            int bad = http("MKCOL", top, "Content-Length: 0\r\n", -1, 0, -1, &mem, &mlen) != 201;
            for (char *l = strtok(list, "\n"); l && !bad; l = strtok(NULL, "\n"))
                bad = upload(l, top, 0, 0);
            line[0] = bad ? '-' : '!';
            while (write(sentfd, line, 10) < 0 && errno == EINTR)
                ;
            _exit(0);
        }
    }
}
static void drag_out(const char *id) {
    if (!dragged || !getenv("DISPLAY"))
        return;
    unsigned mine = __atomic_add_fetch(&dragged->armed, 1, __ATOMIC_ACQ_REL);
    if (strlen(id) == 8 && strspn(id, "0123456789abcdef") == 8 && detach(sentfd)) {
        edges(id, mine);
        _exit(0);
    }
}

// The Mac shares a folder: it goes in the Files sidebar as "Mac". With davfs2 the root supervisor mounts it at
// /mnt/Mac (install.sh); without it GNOME's own WebDAV (gvfs) mounts dav://10.0.2.2/, so a stock desktop needs
// nothing installed. Runs on each SHARE answer (about every 30 s): cheap once all is in place.
static void share_shown(void) {
    int davfs = !access("/etc/systemd/system/mnt-Mac.mount", F_OK);
    const char *uri = davfs ? "file:///mnt/Mac" : "dav://10.0.2.2/";
    if (!davfs) {
        char gv[96];
        snprintf(gv, sizeof gv, "/run/user/%u/gvfs/dav:host=10.0.2.2,ssl=false", (unsigned)getuid());
        if (access(gv, F_OK)) { // in the background: the bookmark follows on a later SHARE, once it is mounted
            if (system("(timeout 10 gio mount dav://10.0.2.2/ </dev/null >/dev/null 2>&1 &)")) {}
            return;
        }
    }
    const char *home = getenv("HOME");
    if (!home || !*home)
        return;
    char dir[4096], path[4200];
    snprintf(dir, sizeof dir, "%s/.config/gtk-3.0", home);
    snprintf(path, sizeof path, "%s/bookmarks", dir);
    char have[65536];
    size_t n = 0;
    int rd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (rd < 0 && errno != ENOENT)
        return; // unreadable (or a link): never append without having looked
    if (rd >= 0) {
        struct stat st;
        ssize_t r = 0;
        if (fstat(rd, &st) || !S_ISREG(st.st_mode) || st.st_size >= (off_t)sizeof have) {
            close(rd);
            return; // not a plain file, or larger than any real bookmark list: leave it alone
        }
        while (n < sizeof have - 1 && (r = read(rd, have + n, sizeof have - 1 - n)) > 0)
            n += (size_t)r;
        close(rd);
        if (r < 0)
            return;
    }
    have[n] = 0;
    size_t ul = strlen(uri);
    for (char *l = have; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
        if (!strncmp(l, uri, ul) && (l[ul] == ' ' || l[ul] == '\n' || !l[ul]))
            return; // already there
    char cfg[4096];
    snprintf(cfg, sizeof cfg, "%s/.config", home);
    mkdir(cfg, 0700);
    mkdir(dir, 0700);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return;
    char line[160];
    int len = snprintf(line, sizeof line, "%s%s Mac\n", n && have[n - 1] != '\n' ? "\n" : "", uri);
    if (write(fd, line, (size_t)len) != len)
        perror("sfagent: bookmark");
    close(fd);
}

// Something changed on the Mac in a folder it shares (a path under the share, "" for its top). Linux sees such changes
// only when it looks, so file managers with that folder open are told: GNOME Files through its extension
// (nautilus-superfast.c), KDE's with the signal KDE has for this. Not at once: davfs2 answers from its cache for a second.
static struct { char *path; long long due; } stale[16];
static void folder_changed(const char *path) {
    int at = 0;
    for (int i = 0; i < 16; ++i) {
        if (stale[i].path && !strcmp(stale[i].path, path))
            return; // told soon, and that is after this change
        if (!stale[i].path)
            at = i;
    }
    if (stale[at].path)
        return; // 16 folders at once: the rest shows on the next look
    stale[at].path = strdup(path), stale[at].due = now() + 2500;
}
static void tell_folders(void) {
    char *path = NULL;
    for (int i = 0; i < 16 && !path; ++i)
        if (stale[i].path && now() >= stale[i].due)
            path = stale[i].path, stale[i].path = NULL;
    if (!path)
        return;
    char uri[8192], cmd[2 * sizeof uri + 512], *rest = path;
    snprintf(uri, sizeof uri, access("/etc/systemd/system/mnt-Mac.mount", F_OK) ? "dav://10.0.2.2" : "file:///mnt/Mac");
    int bad = 0;
    for (char *part; !bad && (part = strtok_r(rest, "/", &rest));)
        bad = !plain(part, strlen(part)) || url_put(uri, sizeof uri, part);
    free(path);
    if (bad || strpbrk(uri, "'\"\\$`"))
        return;
    snprintf(cmd, sizeof cmd, "(timeout 5 gdbus emit --session --object-path /org/superfast/Files --signal org.superfast.Files.Changed \"'%s'\"; "
             "timeout 5 gdbus emit --session --object-path / --signal org.kde.KDirNotify.FilesAdded \"'%s'\") </dev/null >/dev/null 2>&1 &", uri, uri);
    if (system(cmd)) {}
}

// The pointer has its own thread: it reads everything the Mac sends and places the pointer at once; the rest goes
// to run() in order. run() waits on clipboard tools (each about 0.1 s under emulation, twice a second) and the
// desktop check, and a pointer placed from there froze for that long every second or so.
struct item { struct item *next; int type; char s[]; };
static struct item *inbox, **inbox_end = &inbox;
static pthread_mutex_t inbox_mu = PTHREAD_MUTEX_INITIALIZER;
static int wake[2] = {-1, -1}, reader_gone;
// The reader uses no stdio and touches nothing of run()'s: workers fork from run() without exec (files()), and
// a lock held here at that moment would stay held in the child. malloc is fork-safe in glibc and musl.
static void from_reader(int type, const char *s) {
    if (type == POS) {
        int x, y;
        if (__atomic_load_n(&tablet, __ATOMIC_ACQUIRE) >= 0 && pair(s, &x, &y))
            px = x, py = y; // only this thread uses them
        return;
    }
    size_t n = strlen(s);
    struct item *it = malloc(sizeof *it + n + 1);
    if (!it)
        return;
    it->next = NULL, it->type = type;
    memcpy(it->s, s, n + 1);
    pthread_mutex_lock(&inbox_mu);
    *inbox_end = it, inbox_end = &it->next;
    pthread_mutex_unlock(&inbox_mu);
    if (write(wake[1], "x", 1) < 0) {} // full: run() is already due to look
}
static void *reader(void *arg) {
    int fd = (int)(intptr_t)arg;
    for (;;) {
        struct pollfd f = {fd, POLLIN, 0};
        if (poll(&f, 1, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (f.revents & (POLLHUP | POLLERR | POLLNVAL))
            break;
        unsigned char buf[16384];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            feed(buf, (size_t)n);
            if (px >= 0) { // coalesced per read
                place(px, py);
                px = -1;
            }
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR))
            break;
    }
    __atomic_store_n(&reader_gone, 1, __ATOMIC_RELEASE);
    if (write(wake[1], "x", 1) < 0) {}
    return NULL;
}

static int run(int fd) {
    long long hello = 0, next_clip = 0, next_img = 0, retry = 0, share = 0, refresh = 0;
    int done[2];
    if (donerd < 0 && !pipe2(done, O_CLOEXEC)) {
        donerd = done[0], donefd = done[1];
        fcntl(donerd, F_SETFL, O_NONBLOCK); // the workers' end blocks, so a record is never lost
    }
    if (sentrd < 0 && !pipe2(done, O_CLOEXEC)) {
        sentrd = done[0], sentfd = done[1];
        fcntl(sentrd, F_SETFL, O_NONBLOCK);
        void *m = mmap(NULL, sizeof *newest, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        newest = m == MAP_FAILED ? NULL : m;
        m = mmap(NULL, sizeof *dragged, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        dragged = m == MAP_FAILED ? NULL : m;
    }
    pthread_t rt;
    if (pipe2(wake, O_CLOEXEC | O_NONBLOCK))
        return -1;
    dispatch = from_reader;
    int e = pthread_create(&rt, NULL, reader, (void *)(intptr_t)fd);
    if (e) {
        errno = e;
        return -1;
    }
    pthread_detach(rt);
    for (;;) {
        long long t = now();
        if (t >= refresh) {
            desktop();
            refresh = t + 10000;
        }
        if (!queued && t >= hello) {
            int abs = __atomic_load_n(&tablet, __ATOMIC_ACQUIRE) >= 0;
            frame(SIZE, abs ? "U" : "R");
            if (abs)
                frame(POS, "");
            if (copyimg)
                frame(IMGSHARE, ""); // the Mac may stage copied images for us to fetch
            if (t >= share) {
                frame(SHARE, "");
                share = t + 30000;
            }
            hello = t + 1000;
        }
        tell_folders();
        if (pasted) // the Mac's text was just written: give the new owner time before reading back
            next_clip = next_img = t + 1000, pasted = 0;
        if (!sent && queued <= 32 && paste && t >= next_clip) {
            clipboard();
            next_clip = t + 500;
        }
        if (!sent && queued <= 32 && t >= next_img) { // an image is read whole: once a second is enough
            clipboard_rich();
            next_img = t + 1000;
        }
        int room = queued + 16 * 12 <= sizeof tx; // every record read must fit as a DONE frame
        struct pollfd pf[3] = {{fd, queued ? POLLOUT : 0, 0}, {wake[0], POLLIN, 0}, {donerd, POLLIN, 0}};
        if (poll(pf, donerd >= 0 && room ? 3 : 2, 100) < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        struct pollfd f = pf[0];
        if (pf[1].revents & POLLIN) {
            char drain[256];
            while (read(wake[0], drain, sizeof drain) > 0) {}
        }
        if (__atomic_load_n(&reader_gone, __ATOMIC_ACQUIRE)) {
            errno = EIO;
            return -1;
        }
        for (;;) { // what the reader handed over, in order
            pthread_mutex_lock(&inbox_mu);
            struct item *it = inbox;
            if (it && !(inbox = it->next))
                inbox_end = &inbox;
            pthread_mutex_unlock(&inbox_mu);
            if (!it)
                break;
            receive(it->type, it->s);
            free(it);
        }
        if (donerd >= 0 && room && (pf[2].revents & POLLIN)) { // workers' records are 8 bytes, written whole
            char ids[8 * 16];
            ssize_t n = read(donerd, ids, sizeof ids);
            for (ssize_t i = 0; i + 8 <= n; i += 8)
                if (ids[i + 7] == '\n') {
                    ids[i + 7] = 0;
                    frame(DONE, ids + i);
                }
        }
        char up[10]; // "+ID\n" or "-ID\n", written whole
        while (sentrd >= 0 && queued + sizeof offering + 5 <= sizeof tx && read(sentrd, up, sizeof up) == sizeof up) {
            up[9] = 0;
            if (up[0] == '=') { // a drag's files are known
                if (!strncmp(dragged->list, up + 1, 8))
                    frame(DRAG, dragged->list);
            } else if (up[0] == '!') // and they are on the Mac
                frame(READY, up + 1);
            else if (up[0] == '+' && !strncmp(offering, up + 1, 8)) // still the newest copy
                frame(FILES, offering);
            else
                frame(FAILED, up + 1); // the Mac removes what arrived
        }
        if (f.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            errno = EIO;
            return -1;
        }
        if (f.revents & POLLOUT) {
            ssize_t n = write(fd, tx + sent, queued - sent);
            if (n > 0) {
                sent += n;
                if (sent == queued)
                    sent = queued = 0;
            } else if (n < 0 && errno != EAGAIN && errno != EINTR)
                return -1;
        }
        // Only validated integers enter these commands.
        char cmd[128];
        if (resize && width && (width != applied_w || height != applied_h) && t >= retry) {
            if (write(requests, "D", 1) < 0 && errno != EAGAIN)
                perror("sfagent: display request");
            snprintf(cmd, sizeof cmd, "timeout 5 /usr/local/libexec/sfresize %d %d", width, height);
            if (!system(cmd))
                applied_w = width, applied_h = height;
            retry = t + 3000;
        }
    }
}

// src/pc.c exposes the host UTC clock directly, independent of network and COM2 latency.
static void sync_clock(void) {
    int fd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    struct rtc_time r;
    if (!ioctl(fd, RTC_RD_TIME, &r)) {
        struct tm tm = {.tm_year = r.tm_year, .tm_mon = r.tm_mon, .tm_mday = r.tm_mday,
                        .tm_hour = r.tm_hour, .tm_min = r.tm_min, .tm_sec = r.tm_sec};
        struct timespec host = {.tv_sec = timegm(&tm)};
        if (host.tv_sec > 0 && llabs(host.tv_sec - time(NULL)) > 2 &&
            clock_settime(CLOCK_REALTIME, &host))
            perror("sfagent: clock");
    }
    close(fd);
}

// One fixed operation across the privilege boundary. Never execute guest text.
static int supervise(int pipefd, pid_t child) {
    struct pollfd p = {pipefd, POLLIN, 0};
    long long clock_due = 0, mount_due = 0;
    for (;;) {
        long long t = now();
        if (t >= clock_due) {
            sync_clock();
            clock_due = t + 60000;
        }
        int n = poll(&p, 1, 1000);
        if (n < 0 && errno == EINTR)
            continue;
        if (!n)
            continue;
        char buf[128];
        if (n < 0 || (n = (int)read(pipefd, buf, sizeof buf)) <= 0)
            break;
        if (memchr(buf, 'D', (size_t)n))
            drm_reprobe();
        if (memchr(buf, 'M', (size_t)n) && now() >= mount_due) {
            mount_due = now() + 25000;
            if (!access("/etc/systemd/system/mnt-Mac.mount", F_OK))
                system("/usr/bin/systemctl --no-block start mnt-Mac.mount");
        }
    }
    waitpid(child, NULL, 0);
    return 1; // restart on disconnect
}

// Fetch just the display variables published by the user's graphical session.
// Never source or evaluate the output as shell code.
static void session(void) {
    FILE *f = popen("timeout 3 systemctl --user show-environment 2>/dev/null", "r");
    if (!f)
        return;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v)
            continue;
        *v++ = 0;
        v[strcspn(v, "\n")] = 0;
        if (!strcmp(line, "DISPLAY") || !strcmp(line, "WAYLAND_DISPLAY") || !strcmp(line, "XAUTHORITY"))
            setenv(line, v, 1);
    }
    pclose(f);
}

int main(int argc, char **argv) {
    struct passwd *user = argc == 2 ? getpwuid((uid_t)strtoul(argv[1], NULL, 10)) : NULL;
    if (!user || !user->pw_uid) {
        fprintf(stderr, "usage: sfagent DESKTOP_UID (non-root)\n");
        return 1;
    }
    int fd = open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    struct termios tty;
    if (fd < 0 || ioctl(fd, TIOCEXCL) || tcgetattr(fd, &tty)) {
        perror("sfagent: /dev/ttyS1");
        return 1;
    }
    cfmakeraw(&tty);
    tty.c_cflag = (tty.c_cflag & ~(CSTOPB | CRTSCTS)) | CLOCAL | CREAD;
    cfsetispeed(&tty, B115200);
    cfsetospeed(&tty, B115200);
    if (tcsetattr(fd, TCSANOW, &tty)) {
        perror("sfagent: raw tty");
        return 1;
    }
    tablet = new_tablet();
    if (tablet < 0)
        perror("sfagent: uinput unavailable");
    int channel[2];
    if (pipe2(channel, O_CLOEXEC | O_NONBLOCK))
        return 1;
    pid_t pid = fork();
    if (pid < 0)
        return 1;
    if (pid) {
        close(channel[1]);
        close(fd);
        if (tablet >= 0)
            close(tablet);
        return supervise(channel[0], pid);
    }
    close(channel[0]);
    requests = channel[1];
    if (initgroups(user->pw_name, user->pw_gid) || setgid(user->pw_gid) || setuid(user->pw_uid)) {
        perror("sfagent: drop privileges");
        return 1;
    }
    char runtime[64];
    snprintf(runtime, sizeof runtime, "/run/user/%u", (unsigned)getuid());
    setenv("XDG_RUNTIME_DIR", runtime, 1);
    setenv("HOME", user->pw_dir, 1);
    setenv("USER", user->pw_name, 1);
    signal(SIGPIPE, SIG_IGN);
    run(fd);
    perror("sfagent: COM2");
    return 1;
}
#endif
