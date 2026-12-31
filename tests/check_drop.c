// SPDX-License-Identifier: GPL-3.0-only
// make build/check_drop && build/check_drop
#include "../src/drop.h"
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails, checks;
static void check(const char *name, int ok) {
    checks++;
    if (!ok)
        fprintf(stderr, "FAIL %s\n", name), fails++;
}
static char root[256], share[512], dropped[512], srcdir[512], race_cmd[600];
static void *racer(void *arg) {
    (void)arg;
    usleep(500);
    return (void *)(long)system(race_cmd);
}
static void *claimer(void *arg) {
    __atomic_fetch_add((int *)arg, drop_claim("deadbeef"), __ATOMIC_SEQ_CST);
    return 0;
}
static void path(char *b, const char *dir, const char *name) { snprintf(b, 512, "%s/%s", dir, name); }
static void put(const char *p, const char *data) { // a file, parent already there
    FILE *f = fopen(p, "w");
    if (!f || fputs(data, f) < 0 || fclose(f))
        fprintf(stderr, "cannot write %s\n", p), exit(1);
}
static int same(const char *p, const char *data) {
    char b[64];
    FILE *f = fopen(p, "r");
    if (!f)
        return 0;
    int n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    return n == (int)strlen(data) && !memcmp(b, data, n);
}
static int isdir(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}
static char *list2(const char *a, const char *b) { // one drop_copy call with two paths
    const char *paths[2] = {a, b};
    return drop_copy(share, paths, 2);
}
int main(void) {
    char tmpl[] = "/tmp/sfdropXXXXXX";
    if (!mkdtemp(tmpl))
        return perror("mkdtemp"), 1;
    snprintf(root, sizeof root, "%s", tmpl);
    path(share, root, "share");
    strcpy(dropped, share);
    path(srcdir, root, "src");
    if (mkdir(share, 0777) || mkdir(srcdir, 0777))
        return perror("mkdir"), 1;

    char p[512], q[512], r[512];
    path(p, srcdir, "a.txt");
    put(p, "one");
    const char *one[1] = {p};
    char *l = drop_copy(share, one, 1);
    check("file-list", l && !strcmp(l, "a.txt"));
    path(q, dropped, "a.txt");
    check("file-copied", same(q, "one"));
    free(l);

    l = drop_copy(share, one, 1); // a.txt is taken: "a 2.txt", through "a 3.txt"
    check("rename-2", l && !strcmp(l, "a 2.txt"));
    path(q, dropped, "a 2.txt");
    check("rename-2-copied", same(q, "one"));
    free(l);
    l = drop_copy(share, one, 1);
    check("rename-3", l && !strcmp(l, "a 3.txt"));
    free(l);
    path(q, dropped, "a.txt");
    check("rename-keeps-original", same(q, "one"));

    path(p, srcdir, "README"); // no extension
    put(p, "r");
    path(q, dropped, "README");
    put(q, "old");
    const char *rp[1] = {p};
    l = drop_copy(share, rp, 1);
    check("rename-noext", l && !strcmp(l, "README 2"));
    free(l);

    path(p, srcdir, ".cfg"); // a leading dot is not an extension
    put(p, "c");
    path(q, dropped, ".cfg");
    put(q, "old");
    const char *cp[1] = {p};
    l = drop_copy(share, cp, 1);
    check("rename-hidden", l && !strcmp(l, ".cfg 2"));
    free(l);

    path(p, srcdir, "a.tar.gz"); // only the last extension moves
    put(p, "t");
    path(q, dropped, "a.tar.gz");
    put(q, "old");
    const char *tp[1] = {p};
    l = drop_copy(share, tp, 1);
    check("rename-multidot", l && !strcmp(l, "a.tar 2.gz"));
    free(l);

    path(p, srcdir, "my file.txt"); // spaces, dropped beside a missing path
    put(p, "s");
    path(q, root, "missing");
    l = list2(q, p);
    check("space-and-missing", l && !strcmp(l, "my file.txt"));
    free(l);
    l = drop_copy(share, (const char *const[]){q}, 1);
    check("only-missing", l == 0);
    check("no-share", drop_copy(0, one, 1) == 0 && drop_copy("", one, 1) == 0 && drop_copy(share, 0, 1) == 0 && drop_copy(share, one, 0) == 0);

    path(p, srcdir, "folder"); // a folder, copied whole, then renamed on a clash
    if (mkdir(p, 0777))
        return perror("mkdir"), 1;
    path(q, p, "top.txt");
    put(q, "top");
    path(r, p, "sub");
    if (mkdir(r, 0777))
        return perror("mkdir"), 1;
    path(q, r, "deep.txt");
    put(q, "deep");
    const char *fp[1] = {p};
    l = drop_copy(share, fp, 1);
    check("folder-list", l && !strcmp(l, "folder"));
    free(l);
    path(q, dropped, "folder/sub/deep.txt");
    check("folder-deep", same(q, "deep"));
    path(q, dropped, "folder/top.txt");
    check("folder-top", same(q, "top"));
    l = drop_copy(share, fp, 1);
    check("folder-rename", l && !strcmp(l, "folder 2"));
    free(l);
    path(q, dropped, "folder 2/sub/deep.txt");
    check("folder-rename-deep", same(q, "deep"));

    path(p, srcdir, "dtree"); // 31 levels and a file fit; 33 levels stop, leaving nothing
    if (mkdir(p, 0777))
        return perror("mkdir"), 1;
    char deep[512], tail[512], want[512];
    snprintf(deep, sizeof deep, "%s", p);
    snprintf(tail, sizeof tail, "%s", "dtree");
    for (int i = 0; i < 31; i++) {
        path(q, deep, "d");
        if (mkdir(q, 0777))
            return perror("mkdir"), 1;
        snprintf(deep, sizeof deep, "%s", q);
        char t2[512];
        snprintf(t2, sizeof t2, "%s/d", tail);
        snprintf(tail, sizeof tail, "%s", t2);
    }
    path(q, deep, "leaf.txt");
    put(q, "leaf");
    const char *dp[1] = {p};
    l = drop_copy(share, dp, 1);
    check("depth-32-list", l && !strcmp(l, "dtree")); // names only now (staged batch)
    free(l);
    snprintf(want, sizeof want, "%s/%s/leaf.txt", dropped, tail);
    check("depth-32-copied", same(want, "leaf"));

    path(p, srcdir, "d33");
    if (mkdir(p, 0777))
        return perror("mkdir"), 1;
    snprintf(deep, sizeof deep, "%s", p);
    for (int i = 0; i < 33; i++) {
        path(q, deep, "d");
        if (mkdir(q, 0777))
            return perror("mkdir"), 1;
        snprintf(deep, sizeof deep, "%s", q);
    }
    const char *d33p[1] = {p};
    check("depth-33-stops", drop_copy(share, d33p, 1) == 0);
    path(q, dropped, "d33");
    struct stat deepst;
    check("depth-33-no-partial", stat(q, &deepst) != 0);

    path(p, srcdir, "one.txt"); // two items in one call, listed in order, no trailing newline
    put(p, "1");
    path(q, srcdir, "two.txt");
    put(q, "2");
    l = list2(p, q);
    check("two-list", l && !strcmp(l, "one.txt\ntwo.txt"));
    free(l);

    char slashed[512]; // a share spelled with a trailing slash
    snprintf(slashed, sizeof slashed, "%s/", share);
    path(p, srcdir, "slash.txt");
    put(p, "x");
    const char *sp[1] = {p};
    l = drop_copy(slashed, sp, 1);
    check("trailing-slash", l && !strcmp(l, "slash.txt"));
    free(l);

    path(p, srcdir, "héllo→.txt"); // UTF-8 in a file name
    put(p, "u");
    const char *up[1] = {p};
    l = drop_copy(share, up, 1);
    check("utf8-name", l && !strcmp(l, "héllo→.txt"));
    free(l);
    check("dropped-is-dir", isdir(dropped));

    path(p, root, "secret.txt"); // symlinks inside a dropped folder are skipped, never followed
    put(p, "SECRET");
    path(q, srcdir, "linkfolder");
    if (mkdir(q, 0777))
        return perror("mkdir"), 1;
    path(r, q, "top.txt");
    put(r, "top");
    char secret[512];
    snprintf(secret, sizeof secret, "%s", p);
    path(r, q, "leak.txt");
    if (symlink(secret, r))
        return perror("symlink"), 1;
    path(r, q, "up");
    if (symlink(root, r))
        return perror("symlink"), 1;
    char lf[512];
    snprintf(lf, sizeof lf, "%s", q);
    const char *lp[1] = {lf};
    l = drop_copy(share, lp, 1);
    check("linkfolder-list", l && !strcmp(l, "linkfolder"));
    free(l);
    path(r, dropped, "linkfolder/top.txt");
    check("linkfolder-top", same(r, "top"));
    struct stat lst;
    path(r, dropped, "linkfolder/leak.txt");
    check("link-not-copied", stat(r, &lst) != 0);
    path(r, dropped, "linkfolder/up");
    check("dirlink-not-copied", stat(r, &lst) != 0);

    path(p, srcdir, "alink.txt"); // a top-level symlink drop copies nothing
    if (symlink(secret, p))
        return perror("symlink"), 1;
    const char *ap[1] = {p};
    check("top-link-skipped", drop_copy(share, ap, 1) == 0);

    path(p, srcdir, "rofolder"); // a read-only folder still copies, and keeps its mode
    if (mkdir(p, 0777))
        return perror("mkdir"), 1;
    path(q, p, "kid.txt");
    put(q, "kid");
    if (chmod(p, 0555))
        return perror("chmod"), 1;
    const char *rop[1] = {p};
    l = drop_copy(share, rop, 1);
    check("rofolder-list", l && !strcmp(l, "rofolder"));
    free(l);
    path(q, dropped, "rofolder/kid.txt");
    check("rofolder-kid", same(q, "kid"));
    path(q, dropped, "rofolder");
    check("rofolder-mode", !stat(q, &lst) && (lst.st_mode & 0777) == 0555);
    chmod(p, 0755);
    chmod(q, 0755);

    snprintf(p, sizeof p, "%s/bad\nname.txt", srcdir); // a newline in a name cannot enter the guest list
    put(p, "bad");
    const char *bp[1] = {p};
    check("newline-skipped", drop_copy(share, bp, 1) == 0);
    path(q, srcdir, "good.txt");
    put(q, "good");
    l = list2(p, q);
    check("newline-beside-good", l && !strcmp(l, "good.txt"));
    free(l);

    const char *items[] = {q, q};
    char *batch = drop_stage(items, 2);
    check("batch names", batch && !strcmp(batch + 7, "\ngood.txt\ngood 2.txt"));
    if (batch) {
        batch[7] = 0;
        snprintf(p, sizeof p, "%s/_drop/%s", drop_root(), batch);
        check("private stage", !stat(drop_root(), &lst) && !(lst.st_mode & 077));
        drop_done("../oops");
        check("invalid acknowledgment", isdir(p));
        drop_done(batch);
        check("batch removed", !isdir(p) && same(q, "good"));
        free(batch);
    }

    path(p, srcdir, "one.txt"); // a paste batch: the type 12 payload is this staging list verbatim
    const char *paste_items[] = {q, p};
    char *pbatch = drop_stage(paste_items, 2);
    check("paste-batch-format", pbatch && pbatch[0] == 'b' && pbatch[7] == '\n' && !strcmp(pbatch + 8, "good.txt\none.txt"));
    if (pbatch) {
        snprintf(p, sizeof p, "%s/_drop/%.7s/good.txt", drop_root(), pbatch);
        check("paste-staged-good", same(p, "good"));
        snprintf(p, sizeof p, "%s/_drop/%.7s/one.txt", drop_root(), pbatch);
        check("paste-staged-one", same(p, "1"));
        char pid[8] = {0};
        memcpy(pid, pbatch, 7);
        drop_done(pid);
        snprintf(p, sizeof p, "%s/_drop/%s", drop_root(), pid);
        check("paste-batch-removed", !isdir(p));
        free(pbatch);
    }
    { // drop_claim: _out is private, a non-directory or bad ID never claims, and exactly one concurrent claim wins
        char outd[512], outroot[512];
        snprintf(outroot, sizeof outroot, "%s/_out", drop_root());
        check("out-private", !stat(outroot, &lst) && S_ISDIR(lst.st_mode) && !(lst.st_mode & 077));
        snprintf(outd, sizeof outd, "%s/deadbeef", outroot);
        if (mkdir(outd, 0777))
            return perror("mkdir"), 1;
        path(p, outd, "f.txt");
        put(p, "claimed");
        snprintf(p, sizeof p, "%s/12345678", outroot);
        put(p, "notdir");
        check("claim-notdir", !drop_claim("12345678"));
        check("claim-bad-id", !drop_claim("../deadbeef") && !drop_claim("DEADBEEF") && !drop_claim("deadbee"));
        pthread_t th[8];
        int wins = 0;
        for (int i = 0; i < 8; i++)
            if (pthread_create(&th[i], 0, claimer, &wins))
                return perror("pthread_create"), 1;
        for (int i = 0; i < 8; i++)
            pthread_join(th[i], 0);
        check("claim-one-winner", wins == 1);
        check("claim-twice", !drop_claim("deadbeef"));
        snprintf(p, sizeof p, "%s/deadbeef/f.txt", drop_root());
        check("claim-moved", same(p, "claimed"));
    }
    { // 1000 small files in one folder, and 1000 drops of one name
        char many[512], paths[512];
        path(many, srcdir, "many");
        if (mkdir(many, 0777))
            return perror("mkdir"), 1;
        for (int i = 0; i < 1000; i++) {
            char nm[32], val[32];
            snprintf(nm, sizeof nm, "f%04d.txt", i);
            snprintf(val, sizeof val, "v%d", i);
            path(paths, many, nm);
            put(paths, val);
        }
        const char *mp[1] = {many};
        l = drop_copy(share, mp, 1);
        check("many-list", l && !strcmp(l, "many"));
        free(l);
        char md[512];
        path(md, dropped, "many");
        int n = 0, ok = isdir(md);
        DIR *d = opendir(md);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                    n++;
            closedir(d);
        }
        check("many-count", ok && n == 1000);
        path(paths, md, "f0000.txt");
        check("many-first", same(paths, "v0"));
        path(paths, md, "f0999.txt");
        check("many-last", same(paths, "v999"));

        path(p, srcdir, "same.txt");
        put(p, "same");
        const char *sp1000[1000];
        for (int i = 0; i < 1000; i++)
            sp1000[i] = p;
        l = drop_copy(share, sp1000, 1000);
        int lines = 0;
        if (l)
            for (char *s = l; *s; s++)
                lines += *s == '\n';
        check("many-same-list", l && lines == 999 && !strncmp(l, "same.txt\n", 9));
        check("many-same-last", l && strstr(l, "\nsame 1000.txt") && !strstr(l, "same 1001.txt"));
        path(q, dropped, "same 1000.txt");
        check("many-same-copied", same(q, "same"));
        free(l);
    }
    { // a 2 GB sparse file stays sparse and keeps its size and ends
        path(p, srcdir, "sparse.bin");
        int fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0644);
        off_t big = (off_t)2 << 30;
        if (fd < 0 || ftruncate(fd, big) || pwrite(fd, "HEAD", 4, 0) != 4 || pwrite(fd, "TAIL", 4, big - 4) != 4 || close(fd))
            return perror("sparse"), 1;
        const char *spp[1] = {p};
        l = drop_copy(share, spp, 1);
        check("sparse-list", l && !strcmp(l, "sparse.bin"));
        free(l);
        path(q, dropped, "sparse.bin");
        struct stat sst, dst;
        char h[5] = {0}, t[5] = {0};
        int dfd = open(q, O_RDONLY | O_CLOEXEC);
        check("sparse-size", !stat(p, &sst) && !stat(q, &dst) && dst.st_size == sst.st_size);
        if (dfd >= 0) {
            ssize_t g1 = pread(dfd, h, 4, 0), g2 = pread(dfd, t, 4, big - 4);
            close(dfd);
            if (g1 != 4 || g2 != 4 || strcmp(h, "HEAD") || strcmp(t, "TAIL"))
                fprintf(stderr, "sparse got %zd %zd h=%s t=%s size=%lld\n", g1, g2, h, t, (long long)dst.st_size);
            check("sparse-contents", g1 == 4 && g2 == 4 && !strcmp(h, "HEAD") && !strcmp(t, "TAIL"));
        } else
            check("sparse-contents", 0);
        check("sparse-stays-sparse", !stat(q, &dst) && dst.st_blocks * 512 < 64 * 1024 * 1024);
    }
    { // Unicode names: scripts, emoji, combining marks, and a 254-byte name that clashes
        const char *names[] = {"日本語.txt", "emoji 😀.bin", "combining e\xcc\x81.txt", "العربية.txt"};
        for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
            path(p, srcdir, names[i]);
            put(p, "u");
            const char *np[1] = {p};
            l = drop_copy(share, np, 1);
            check("unicode-name", l && !strcmp(l, names[i]));
            free(l);
            path(q, dropped, names[i]);
            check("unicode-copied", same(q, "u"));
        }
        char longname[512] = "";
        for (int i = 0; i < 125; i++)
            strcat(longname, "é");
        strcat(longname, ".txt");
        path(p, srcdir, longname);
        put(p, "long1");
        const char *lpng[1] = {p};
        l = drop_copy(share, lpng, 1);
        check("unicode-long-first", l && !strcmp(l, longname));
        free(l);
        path(q, dropped, longname);
        check("unicode-long-copied", same(q, "long1"));
        l = drop_copy(share, lpng, 1);
        check("unicode-long-rename", l && strlen(l) <= 255 && strlen(l) > 0 && strcmp(l, longname));
        if (l) {
            path(q, dropped, l);
            check("unicode-long-renamed-copied", same(q, "long2") || same(q, "long1"));
        }
        free(l);
        path(q, dropped, longname);
        check("unicode-long-original-kept", same(q, "long1"));
        put(p, "long2");
        l = drop_copy(share, lpng, 1);
        if (l) {
            path(q, dropped, l);
            check("unicode-long-second-body", same(q, "long2"));
        } else
            check("unicode-long-second-body", 0);
        free(l);
    }
    { // symlinks: trailing slash, inside links and links in the destination never escape
        char out[512], sec[512];
        path(out, root, "outdir");
        if (mkdir(out, 0777))
            return perror("mkdir"), 1;
        path(sec, out, "secret.txt");
        put(sec, "OUTSIDE");
        path(p, srcdir, "dirlink");
        if (symlink(out, p))
            return perror("symlink"), 1;
        char slashed[512];
        snprintf(slashed, sizeof slashed, "%s/", p);
        const char *dp2[1] = {slashed};
        check("dirlink-slash-skipped", drop_copy(share, dp2, 1) == 0);
        path(q, dropped, "dirlink");
        struct stat st2;
        check("dirlink-slash-no-dir", lstat(q, &st2) != 0);

        char mix[512], real[512], alias[512], broken[512], subdir[512];
        path(mix, srcdir, "linkmix");
        if (mkdir(mix, 0777))
            return perror("mkdir"), 1;
        path(real, mix, "real.txt");
        put(real, "real");
        path(alias, mix, "alias.txt");
        if (symlink("real.txt", alias))
            return perror("symlink"), 1;
        path(broken, mix, "broken");
        if (symlink("does-not-exist", broken))
            return perror("symlink"), 1;
        path(subdir, mix, "sub");
        if (mkdir(subdir, 0777))
            return perror("mkdir"), 1;
        path(p, subdir, "secretlink");
        if (symlink(sec, p))
            return perror("symlink"), 1;
        const char *mixp[1] = {mix};
        l = drop_copy(share, mixp, 1);
        check("linkmix-list", l && !strcmp(l, "linkmix"));
        free(l);
        path(q, dropped, "linkmix/real.txt");
        check("linkmix-real", same(q, "real"));
        path(q, dropped, "linkmix/alias.txt");
        check("linkmix-alias-skipped", lstat(q, &st2) != 0);
        path(q, dropped, "linkmix/broken");
        check("linkmix-broken-skipped", lstat(q, &st2) != 0);
        path(q, dropped, "linkmix/sub/secretlink");
        check("linkmix-deep-link-skipped", lstat(q, &st2) != 0);

        char esc[512], escold[512];
        path(esc, root, "escape-target.txt");
        put(esc, "KEEP");
        path(escold, share, "victim");
        if (symlink(esc, escold))
            return perror("symlink"), 1;
        path(p, srcdir, "victim");
        put(p, "NEW");
        const char *vp[1] = {p};
        l = drop_copy(share, vp, 1);
        check("dest-link-renamed", l && !strcmp(l, "victim 2"));
        free(l);
        check("dest-link-not-followed", same(esc, "KEEP"));
        path(q, dropped, "victim 2");
        check("dest-link-copy-beside", same(q, "NEW"));
        check("dest-link-still-link", !lstat(escold, &st2) && S_ISLNK(st2.st_mode));

        char evilsrc[512], evilfile[512];
        path(evilsrc, srcdir, "evil");
        if (mkdir(evilsrc, 0777))
            return perror("mkdir"), 1;
        path(evilfile, evilsrc, "x.txt");
        put(evilfile, "X");
        char evilold[512];
        path(evilold, share, "evil");
        if (symlink(out, evilold))
            return perror("symlink"), 1;
        const char *ep[1] = {evilsrc};
        l = drop_copy(share, ep, 1);
        check("dest-dirlink-renamed", l && !strcmp(l, "evil 2"));
        free(l);
        path(q, out, "x.txt");
        struct stat xst;
        check("dest-dirlink-not-followed", lstat(q, &xst) != 0);
        check("dest-dirlink-still-link", !lstat(evilold, &st2) && S_ISLNK(st2.st_mode));
    }
    { // a folder that disappears while its staged copy exists, and while being copied
        char vdir[512], vk[512];
        path(vdir, srcdir, "vanishing");
        if (mkdir(vdir, 0777))
            return perror("mkdir"), 1;
        path(vk, vdir, "kid.txt");
        put(vk, "kid");
        const char *vp[1] = {vdir};
        char *b = drop_stage(vp, 1);
        check("vanish-stage", b && !strcmp(b + 7, "\nvanishing"));
        if (b) {
            char id[16], staged[512];
            snprintf(id, sizeof id, "%.7s", b);
            snprintf(staged, sizeof staged, "%s/_drop/%s/vanishing", drop_root(), id);
            path(q, staged, "kid.txt");
            check("vanish-staged-content", same(q, "kid"));
            unlink(vk);
            rmdir(vdir);
            check("vanish-source-removed", access(vdir, F_OK) != 0);
            check("vanish-staged-intact", same(q, "kid"));
            char rmpath[512];
            snprintf(rmpath, sizeof rmpath, "%s/_drop/%s", drop_root(), id);
            char rmm[600];
            snprintf(rmm, sizeof rmm, "rm -rf '%s'", rmpath);
            if (system(rmm))
                return 1;
            drop_done(id);
            check("vanish-gone", access(rmpath, F_OK) != 0);
            free(b);
        }
        char gdir[512], gk[512];
        path(gdir, srcdir, "gp");
        if (mkdir(gdir, 0777))
            return perror("mkdir"), 1;
        path(gk, gdir, "g.txt");
        put(gk, "g");
        const char *gp[1] = {gdir};
        b = drop_stage(gp, 1);
        check("gone-stage", b && !strcmp(b + 7, "\ngp"));
        if (b) {
            char id[16], staged[512], rmm[600];
            snprintf(id, sizeof id, "%.7s", b);
            snprintf(staged, sizeof staged, "%s/_drop/%s/gp/g.txt", drop_root(), id);
            check("gone-staged-file", same(staged, "g"));
            unlink(gk);
            rmdir(gdir);
            snprintf(rmm, sizeof rmm, "rm -rf '%s/_drop/%s'", drop_root(), id);
            if (system(rmm))
                return 1;
            drop_done(id);
            char spath[512];
            snprintf(spath, sizeof spath, "%s/_drop/%s", drop_root(), id);
            check("gone-clean", access(spath, F_OK) != 0);
            free(b);
        }

        pthread_t th;
        char rdir[512];
        struct stat rst;
        path(rdir, srcdir, "race");
        if (mkdir(rdir, 0777))
            return perror("mkdir"), 1;
        for (int i = 0; i < 800; i++) {
            char nm[32], val[32];
            snprintf(nm, sizeof nm, "r%04d.txt", i);
            snprintf(val, sizeof val, "r%d", i);
            path(q, rdir, nm);
            put(q, val);
        }
        snprintf(race_cmd, sizeof race_cmd, "rm -rf '%s'", rdir);
        if (pthread_create(&th, 0, racer, 0))
            return perror("pthread_create"), 1;
        const char *rp2[1] = {rdir};
        l = drop_copy(share, rp2, 1);
        pthread_join(th, 0);
        if (l) {
            check("vanish-race-success-complete", !strcmp(l, "race"));
            path(q, dropped, "race");
            int cnt = 0;
            DIR *rd = opendir(q);
            if (rd) {
                struct dirent *e;
                while ((e = readdir(rd)))
                    if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                        cnt++;
                closedir(rd);
            }
            check("vanish-race-all-files", cnt == 800);
            free(l);
        } else {
            path(q, dropped, "race");
            check("vanish-race-no-partial", lstat(q, &rst) != 0);
        }
        path(q, rdir, "r0000.txt");
        check("vanish-race-source-gone", lstat(q, &rst) != 0);
    }
    char cmd[512];
    snprintf(cmd, sizeof cmd, "rm -rf %s", root);
    if (system(cmd))
        return 1;
    if (fails) {
        fprintf(stderr, "DROP FAIL %d/%d\n", fails, checks);
        return 1;
    }
    printf("DROP OK %d checks\n", checks);
    return 0;
}
