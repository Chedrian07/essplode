// SPDX-License-Identifier: GPL-3.0-only
// The real COM2 parsers face each other. No desktop, devices or privileges needed.
#define SFAGENT_TEST
#include "../tools/linux/sfagent.c"
#include "../src/guest.h"
#include <assert.h>
#include <sys/wait.h>

static int fileclip = -1, filecalls;
static char filebatch[LIMIT + 1];
static void files(int clip, const char *b) { // the real one forks a worker that fetches over WebDAV
    fileclip = clip, filecalls++;
    strcpy(filebatch, b);
}

static int sawfiles; // what the last look at the clipboard found
static void clipboard_files(int has) { sawfiles = has > 0 && (has & HAS_FILES); } // the real one uploads them

static char from_guest[LIMIT + 1];
static int clips;
static void clip(const char *s) {
    strcpy(from_guest, s);
    clips++;
}
static int imgs, img_len;
static u8 img_head[8];
static void clipimg(const u8 *b, int n) {
    imgs++, img_len = n;
    memcpy(img_head, b, n < 8 ? n : 8);
}
static int deliver(const u8 *b, int n) {
    // Split every header and cross chunk boundaries in the payload.
    for (int i = 0; i < n; i++)
        feed(b + i, 1);
    return 1;
}
static void send_frames(void) {
    for (size_t i = 0; i < queued; i++)
        guest_rx(tx + i, 1);
    queued = 0;
    guest_flush();
}
int main(void) {
    alarm(15);
    guest_init();
    guest_set_tx(deliver);
    guest_set_clip_cb(clip);
    guest_set_clipimg_cb(clipimg);
    tablet = resize = 1;
    guest_native(1600, 900);
    frame(SIZE, "U");
    frame(POS, "");
    frame(CLIP, "héllo 🐧");
    send_frames();
    assert(guest_follows() && guest_pos_ok() && guest_software_cursor());
    assert(width == 1600 && height == 900 && clips == 1 && !strcmp(from_guest, "héllo 🐧"));
    guest_pos(65535, 0);
    guest_flush();
    assert(px == 65535 && py == 0);
    receive(POS, "12+34");
    receive(POS, "12 65536");
    receive(SIZE, "1920 1080;true");
    receive(SIZE, "30 40");
    assert(px == 65535 && py == 0 && width == 1600 && height == 900);
    frame(SIZE, "R");
    send_frames();
    assert(!guest_software_cursor() && !guest_pos_ok() && guest_follows());

    // Files from the Mac: a drop (type 2) and a file copy (type 12), straight from guest.c's framing.
    guest_drop_set("100 200\nbAbC123\nphoto.jpg\nsub dir");
    guest_flush();
    assert(filecalls == 1 && fileclip == 0 && !strcmp(filebatch, "bAbC123\nphoto.jpg\nsub dir"));
    guest_clipfiles_set("bXYZ789\na.txt\n");
    guest_flush();
    assert(filecalls == 2 && fileclip == 1 && !strcmp(filebatch, "bXYZ789\na.txt\n"));
    receive(DROP, "1 2\nbad\nx");                // ID too short
    receive(DROP, "bAbC123\nx");                  // a drop needs its coordinates line
    receive(CLIPFILES, "bAAAAAA\n..");            // dot-dot
    receive(CLIPFILES, "bAAAAAA\na/b");           // a path, not a name
    receive(CLIPFILES, "bAAAAAA\na\n\nb");        // empty name
    receive(CLIPFILES, "bAAAAAA");                // no names
    receive(CLIPFILES, "b-AAAAA\nx");             // not a staging ID
    assert(filecalls == 2);
    char u[64] = "/_drop";
    url_put(u, sizeof u, "a b&%.txt");
    assert(!strcmp(u, "/_drop/a%20b%26%25.txt"));
    char h[] = "/_drop/b1/a%20b&amp;c%2Fd";
    href_decode(h);
    assert(!strcmp(h, "/_drop/b1/a b&c/d"));
    char h2[] = "/x%a", h3[] = "/x%zz%41%00";
    href_decode(h2), href_decode(h3);
    assert(!strcmp(h2, "/x%a") && !strcmp(h3, "/x%zzA%00")); // a cut-off or bad escape stays as it is
    char small[16] = "/_drop";
    assert(url_put(small, sizeof small, "much-too-long-name") == -1);

    copy = "cat >/dev/null";
    guest_clip_set("from Mac");
    guest_flush();
    assert(!strcmp(last, "from Mac"));
    paste = "printf 'from Mac'";
    clipboard();
    assert(!queued);
    paste = "printf ''";
    clipboard();
    send_frames();
    assert(clips == 2 && !*from_guest);
    paste = "printf 'copy\\nfile:///home/sf/a.txt'"; // a file copy offered as text is not sent
    clipboard();
    assert(!queued);

    // Files copied in the guest: not sent as text or as a picture, and their list read as the Mac needs it.
    targets = "printf 'x-special/gnome-copied-files\\nUTF8_STRING\\nimage/png\\n'";
    paste = "printf '/home/sf/a.txt'";
    pasteimg = "printf '\\211PNG\\r\\n\\032\\nPIXELS'";
    clipboard(), clipboard_rich();
    assert(!queued && sawfiles);
    targets = "printf 'UTF8_STRING\\n'";
    paste = "printf '/home/sf/b.txt'"; // a path that is only text
    clipboard(), clipboard_rich();
    assert(queued && !sawfiles);
    send_frames();
    assert(clips == 3 && !strcmp(from_guest, "/home/sf/b.txt"));
    *last = 0;
    char l1[] = "copy\nfile:///a/Report%202026.txt\nfile:///a/Folder%20%C3%A9", l2[] = "# note\r\nfile:///b%25\r\n";
    char out[128];
    assert(uri_paths(l1) == 2 && !strcmp(l1, "/a/Report 2026.txt\n/a/Folder é\n"));
    assert(uri_paths(l2) == 1 && !strcmp(l2, "/b%\n"));
    assert(offer("0123abcd", l1, out, sizeof out, 0) == 2 && !strcmp(out, "0123abcd\nReport 2026.txt\nFolder é"));
    assert(!offer("0123abcd", l1, out, 30, 0)); // no room
    static const char *const refused[] = {"copy\nsftp://host/a", "copy\nfile:///a%00b", "copy\nfile:///a%0Ab", "copy\nfile:///a%2", "copy\nfile:///", "copy", ""};
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        char l[64];
        strcpy(l, refused[i]);
        assert(!uri_paths(l));
    }
    assert(!offer("0123abcd", "/a/x\n/b/X\n", out, sizeof out, 0)); // the same name on the Mac
    assert(!offer("0123abcd", "/a/x:y\n", out, sizeof out, 0) && !offer("0123abcd", "/a/x\\y\n", out, sizeof out, 0));
    assert(!files_on);
    receive(FILES, "1");
    assert(files_on);
    receive(FILES, "0");
    assert(!files_on);

    // Images: a staged image from the Mac goes to the paste worker in image mode; one on the guest's clipboard goes
    // to the Mac as PNG, once, never when text is there too, never the Mac's own image coming back.
    copyimg = "cat >/dev/null";
    receive(IMGSHARE, "bIMG123\nimage.png");
    assert(filecalls == 3 && fileclip == 2 && !strcmp(filebatch, "bIMG123\nimage.png"));
    receive(IMGSHARE, "bIMG123\n../image.png");
    assert(filecalls == 3);
    char home[] = "/tmp/sfagent-test-XXXXXX";
    assert(mkdtemp(home));
    assert(!setenv("HOME", home, 1));
    targets = "printf 'TARGETS\\nimage/png\\n'";
    pasteimg = "printf '\\211PNG\\r\\n\\032\\nPIXELS'";
    clipboard_rich();
    send_frames();
    assert(imgs == 1 && img_len == 14 && !memcmp(img_head, "\x89PNG\r\n\x1a\n", 8));
    clipboard_rich(); // the same image again
    assert(!queued);
    pasteimg = "printf '\\211PNG\\r\\n\\032\\nOTHER'";
    targets = "printf 'image/png\\nUTF8_STRING\\n'"; // text too: the text path sends it
    clipboard_rich();
    assert(!queued);
    targets = "printf 'image/png\\n'";
    pasteimg = "printf 'GIF89a......'"; // not a PNG
    clipboard_rich();
    assert(!queued);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "mkdir -p %s/.cache/superfast-paste/bMAC123 && printf '\\211PNG\\r\\n\\032\\nFROMMAC' > "
             "%s/.cache/superfast-paste/bMAC123/image.png && touch %s/.cache/superfast-paste/.lock", home, home, home);
    assert(!system(cmd));
    pasteimg = "printf '\\211PNG\\r\\n\\032\\nFROMMAC'"; // the Mac's own image, pasted by a worker
    clipboard_rich();
    assert(!queued && imgs == 1);
    char lockpath[128];
    snprintf(lockpath, sizeof lockpath, "%s/.cache/superfast-paste/.lock", home);
    int ready[2];
    assert(!pipe(ready));
    pasteimg = "printf '\\211PNG\\r\\n\\032\\nOTHER'";
    pid_t kid = fork(); // a worker replacing the Mac's image holds the lock: wait, send nothing
    if (!kid) {
        int l = open(lockpath, O_RDWR);
        if (l < 0 || flock(l, LOCK_EX) || write(ready[1], "k", 1) != 1)
            _exit(1);
        sleep(1);
        _exit(0);
    }
    char k;
    assert(read(ready[0], &k, 1) == 1);
    clipboard_rich();
    assert(!queued);
    waitpid(kid, NULL, 0);
    clipboard_rich();
    send_frames();
    assert(imgs == 2 && img_len == 13);
    targets = "printf 'UTF8_STRING\\n'"; // text in between: the same image copied again goes again
    clipboard_rich();
    targets = "printf 'image/png\\n'";
    clipboard_rich();
    send_frames();
    assert(imgs == 3 && img_len == 13);
    paste = "printf 'again'", targets = "printf 'UTF8_STRING\\n'"; // text, a picture, the same text: it goes twice
    clipboard(), clipboard_rich(), send_frames();
    assert(clips == 4 && !strcmp(from_guest, "again"));
    clipboard(), clipboard_rich();
    assert(!queued);
    paste = "exit 1", targets = "printf 'image/png\\n'";
    clipboard(), clipboard_rich(), send_frames();
    assert(clips == 4 && imgs == 4);
    paste = "printf 'again'", targets = "printf 'UTF8_STRING\\n'";
    clipboard(), clipboard_rich(), send_frames();
    assert(clips == 5 && !strcmp(from_guest, "again"));
    paste = "printf 'copy\\nfile:///home/sf/a.txt'", targets = "printf 'x-special/gnome-copied-files\\nUTF8_STRING\\n'"; // and with files between
    clipboard(), clipboard_rich();
    assert(!queued);
    paste = "printf 'again'", targets = "printf 'UTF8_STRING\\n'";
    clipboard(), clipboard_rich(), send_frames();
    assert(clips == 6);
    *last = 0;
    targets = "exit 1"; // a failed TARGETS read sends nothing
    clipboard_rich();
    assert(!queued);
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    assert(!system(cmd));

    static char big[LIMIT + 2];
    memset(big, 'z', LIMIT + 1);
    frame(CLIP, big);
    assert(!queued);
    big[LIMIT] = 0;
    frame(CLIP, big);
    send_frames();
    assert(clips == 7 && !strcmp(from_guest, big));
    const u8 oversized[] = {1, 0, 16, 0, CLIP};
    feed(oversized, sizeof oversized);
    feed((const u8 *)big, LIMIT + 1);
    const u8 bad[] = {3, 0, 0, 0, CLIP, 'a', 0, 'b'};
    feed(bad, sizeof bad);
    assert(!*last);
    guest_clip_set(big);
    guest_flush();
    assert(!strcmp(last, big));
    guest_clip_set("");
    guest_flush();
    assert(!*last);
    int fds[2];
    assert(!pipe(fds));
    requests = fds[1];
    assert(!setenv("SHARE", ".", 1));
    frame(SHARE, "");
    send_frames();
    struct pollfd f = {fds[0], POLLIN, 0};
    char request;
    assert(poll(&f, 1, 2000) == 1 && read(f.fd, &request, 1) == 1 && request == 'M');
    guest_flush();
    close(fds[0]);
    close(fds[1]);
    guest_reset();
    assert(!guest_follows() && !guest_pos_ok());
    frame(POS, "");
    send_frames();
    assert(guest_pos_ok() && !guest_software_cursor()); // original pixel protocol
    puts("Linux agent and guest.c round trips passed");
}
