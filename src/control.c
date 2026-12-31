// SPDX-License-Identifier: GPL-3.0-only
// A line-based control channel on stdin, for scripts (docs/CONTROL.md has every command; "help" prints them):
// shot FILE.ppm | key CODE... | type TEXT | mouse DX DY BUTTONS | regs | status | wait SECONDS | quit.
// CODE is a set 1 scan code in hex; 1xx has the E0 prefix.
#include "q35.h"
#include "gpu.h"
#include "hda.h"
#include "usb.h"
#include "pads.h"
#include "drop.h"
#include "dav.h"
#include "guest.h"
#include "suspend.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "type_keys.h"

static pthread_mutex_t shot_mu = PTHREAD_MUTEX_INITIALIZER; // the control thread and a suspend from the window share pixels
static int shot_locked(const char *name);
int q35_shot(const char *name) {
    pthread_mutex_lock(&shot_mu);
    int ok = shot_locked(name);
    pthread_mutex_unlock(&shot_mu);
    return ok;
}
static int shot_locked(const char *name) {
    Screen s;
    static u8 pixels[GPU_W * GPU_H * 4];
    if (metal_snapshot(pixels))
        s = (Screen){pixels, GPU_W, GPU_H, GPU_W * 4};
    else if (!q35_screen(&s))
        return fprintf(stderr, "control: the display is off\n"), 0;
    FILE *f = fopen(name, "wb");
    if (!f)
        return fprintf(stderr, "control: %s: %s\n", name, strerror(errno)), 0;
    fprintf(f, "P6 %d %d 255\n", s.w, s.h);
    u8 *l = malloc(s.w * 3);
    for (int y = 0; y < s.h; y++) {
        for (int x = 0; x < s.w; x++)
            for (int k = 0; k < 3; k++)
                l[x * 3 + k] = s.p[y * s.pitch + x * 4 + 2 - k];
        fwrite(l, 3, s.w, f);
    }
    free(l);
    fclose(f);
    fprintf(stderr, "control: screen %dx%d\n", s.w, s.h);
    return 1;
}
static void press(int code) {
    q35_key(code, 1), usleep(20000);
    q35_key(code, 0), usleep(20000);
}
static void type(const char *s) {
    for (; *s; s++) {
        int shift, code = type_scan((unsigned char)*s, &shift);
        if (code < 0)
            continue;
        if (shift)
            q35_key(0x2a, 1);
        press(code);
        if (shift)
            q35_key(0x2a, 0);
    }
}
static int line(char *l, int n) { // not stdio: a reader holds its lock, and fflush(0) elsewhere would wait for it
    int k = 0;
    char ch;
    while (read(0, &ch, 1) == 1) {
        if (ch == '\n')
            return l[k] = 0, 1;
        if (k < n - 1)
            l[k++] = ch;
    }
    return 0;
}
static void dump(CPU *c, u64 va, u64 n) {
    u64 pa;
    for (u64 k = 0; k < (n ? n : 64); k++) {
        if (k % 16 == 0)
            fprintf(stderr, "%s%llx:", k ? "\ncontrol: " : "control: ", va + k);
        if (mmu_translate(c, va + k, 0, 0, 0, &pa) || !is_mem(c, pa))
            fprintf(stderr, " ??");
        else
            fprintf(stderr, " %02x", c->ram[pa]);
    }
    fputc('\n', stderr);
}
void window_front(void); // window.m
void window_show(void);
void window_capture(int on);
void window_dragout(int x, int y, const char *dir); // window.m
static int drag_v[3];
static void *drag_thread(void *a) {
    (void)a;
    for (int k = 0; k < drag_v[2]; k++)
        q35_mouse(k / 30 & 1 ? -drag_v[0] : drag_v[0], k / 30 & 1 ? -drag_v[1] : drag_v[1], 0, 1), usleep(8000);
    q35_mouse(0, 0, 0, 0);
    return 0;
}
static void q35_drag(int x, int y, int n) {
    pthread_t t;
    drag_v[0] = x, drag_v[1] = y, drag_v[2] = n;
    pthread_create(&t, 0, drag_thread, 0), pthread_detach(t);
}
/* Watches the display for ms from now on: when pictures come after the next input. */
u64 host_ns(void);
static char watch_name[32];
static int watch_ms;
static volatile u64 watch_t0; // the input
static pthread_t watcher;
static void *watch_thread(void *a) {
    static u8 *was;
    static u64 size;
    Screen s;
    u64 last = 0;
    int n = 0;
    char o[4000], *q = o;
    (void)a;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    for (u64 t = host_ns(); !watch_t0 || t < watch_t0 + watch_ms * 1000000ull; usleep(500), t = host_ns()) {
        if (!q35_screen(&s))
            continue;
        u64 z = (u64)s.pitch * s.h;
        if (z != size)
            was = realloc(was, size = z), memcpy(was, s.p, z);
        if (!memcmp(was, s.p, z))
            continue;
        memcpy(was, s.p, z);
        if (!watch_t0)
            continue;
        last = t - watch_t0, n++;
        if (q < o + sizeof o - 16)
            q += sprintf(q, " %.0f", last / 1e6);
    }
    fprintf(stderr, "control: LAT %-10s %3d pictures, at ms:%.*s\n", watch_name, n, (int)(q - o), o);
    return 0;
}
static const char *const ctl_help[] = {
    "suspend FILE        save machine to FILE and exit with status 5",
    "help                print this list of commands",
    "watch NAME MS       report when pictures change in the MS ms after the next input (see lat)",
    "lat                 wait for watch to finish and print its LAT line",
    "drag DX DY N        hold the left button and make N moves of DX,DY, 8 ms apart (flipping every 30)",
    "sound FILE          save the last 60 s sent to the Mac's sound output as a WAV file",
    "mute on|off         silence or restore the Mac's sound output while the guest keeps playing",
    "shot FILE.ppm       write the display as a PPM picture",
    "key CODE...         press set-1 scan codes in hex (+CODE down, -CODE up; 1xx has the E0 prefix)",
    "type TEXT           type TEXT as keystrokes (US keyboard layout)",
    "mouse DX DY BUTTONS move by DX,DY (DY is down) and set the buttons (1 left, 2 right, 4 middle)",
    "wait SECONDS        wait SECONDS seconds (fractions allowed) before reading the next command",
    "regs                print each CPU's rip, cpl, mode, rflags, cr3, halted, interpreted and exception counts",
    "mem VA [N]          dump N bytes (default 64) at hex VA through the current page tables (?? when unmapped)",
    "code                print the registers, 128 bytes from rip-64, 2048 bytes at rsp, and the interrupt controllers",
    "size W H [PERCENT]  set the display size our driver asks Windows for (clamped; see docs/CONTROL.md)",
    "point X Y           target X,Y screen pixels via guest tools, USB tablet or steering (-1 stops)",
    "share list          print each shared folder name and Mac path",
    "share add PATH      share an existing Mac directory (up to eight)",
    "share remove NAME   stop sharing a folder by name",
    "drop X Y PATH       as if PATH were dropped on the window at X Y (0 to 65535 across it)",
    "dragout X Y DIR     drag what is at screen pixel X Y out of the window; the files go to the Mac folder DIR",
    "where               print pointer X Y (-1 if none/guest-drawn) and route (tools/tablet/relative)",
    "usb list | usb attach VID:PID|LOCATION | usb detach ID   USB passthrough (XHCI=1)",
    "pad 1-4 off | pad 1-4 none|a+b+... [LX LY RX RY LT RT]   a pretend game controller, for tests (XHCI=1 or UHCI=1)",
    "status              print one JSON line: cpus, memory MiB, uptime s, display, cd, disk read/write bytes, audio, net, trim MB, suspended file",
    "cd insert PATH      load a read-only image in the first CD drive",
    "cd eject            empty the first CD drive",
    "front               put the machine's window in front of other apps' windows, without taking the keyboard",
    "show                open the machine's window if it is still inside Essplode (SF_INSIDE=1), else bring it forward, with the keyboard",
    "capture on|off      lock the mouse and keyboard to the machine's window, as a click there does, or let go",
    "net on | net off    plug in or unplug the network cable (NIC link up/down)",
    "cd2 insert PATH     load a read-only image in the second CD drive",
    "cd2 eject           empty the second CD drive",
    "cd3 insert PATH     load a read-only image in the third CD drive",
    "cd3 eject           empty the third CD drive",
    "cd4 insert PATH     load a read-only image in the fourth CD drive",
    "cd4 eject           empty the fourth CD drive",
    "sleep               press the ACPI sleep button (hibernate with Guest Tools configured)",
    "power               press the ACPI power button: the guest shuts down",
    "quit                stop the emulator now, without shutting the guest down",
};
static void help(void) {
    for (int k = 0; k < sizeof ctl_help / sizeof *ctl_help; k++)
        fprintf(stderr, "control: %s\n", ctl_help[k]);
}
static u64 ctl_t0; // when control_loop started, for status uptime
static void json_str(const char *s) {
    if (!s)
        fputs("null", stderr);
    else {
        fputc('"', stderr);
        for (const unsigned char *p = (const unsigned char *)s; *p; p++)
            if (*p == '"' || *p == '\\')
                fprintf(stderr, "\\%c", *p);
            else if (*p == '\n')
                fputs("\\n", stderr);
            else if (*p == '\r')
                fputs("\\r", stderr);
            else if (*p == '\t')
                fputs("\\t", stderr);
            else if (*p < 0x20)
                fprintf(stderr, "\\u%04x", *p);
            else
                fputc(*p, stderr);
        fputc('"', stderr);
    }
}
static void status(CPU *c) {
    CPU *first = cpus[0] ? cpus[0] : c;
    Screen s;
    char *cd = q35_cd_path();
    fprintf(stderr, "{\"cpus\": %d, \"memory_mib\": %llu, \"uptime_s\": %llu, \"display\": ", ncpu,
            (unsigned long long)((first->ramsize + first->hi_size) >> 20), (unsigned long long)((host_ns() - ctl_t0) / 1000000000ull));
    if (q35_screen(&s))
        fprintf(stderr, "\"%dx%d\", \"cd\": ", s.w, s.h);
    else
        fputs("null, \"cd\": ", stderr);
    json_str(cd);
    fprintf(stderr, ", \"disk_read_bytes\": %llu, \"disk_write_bytes\": %llu", q35_disk_read_bytes(), q35_disk_write_bytes());
    fprintf(stderr, ", \"audio\": \"%s\", \"net\": \"%s\", \"trim_mb\": %.1f, \"suspended\": ", q35_audio() ? "on" : "off", q35_network() ? "on" : "off", q35_trim_bytes() / 1e6);
    json_str(suspend_restore_path());
    fputs("}\n", stderr);
    free(cd);
}
static void cd_control(const char *name, const char *a, int (*change)(const char *)) {
    const char *path = NULL;
    if (!strncmp(a, "insert ", 7) && a[7])
        path = a + 7;
    else if (strcmp(a, "eject")) {
        fprintf(stderr, "usage: %s insert PATH or %s eject\n", name, name);
        return;
    }
    int error = change(path);
    if (error)
        fprintf(stderr, "%s %s: %s\n", name, a, strerror(error));
}
void control_loop(CPU *c) {
    char l[2048];
    ctl_t0 = host_ns();
    while (line(l, sizeof l)) {
        char *a = strchr(l, ' ');
        a = a ? *a++ = 0, a : l + strlen(l);
        if (!strcmp(l, "help"))
            help();
        else if (!strcmp(l, "suspend"))
            machine_suspend(a);
        else if (!strcmp(l, "share"))
            share_control(a);
        else if (!strcmp(l, "usb"))
            usb_control(a);
        else if (!strcmp(l, "pad"))
            pads_control(a);
        else if (!strcmp(l, "cd"))
            cd_control(l, a, q35_cd);
        else if (!strcmp(l, "cd2"))
            cd_control(l, a, q35_cd2);
        else if (!strcmp(l, "cd3"))
            cd_control(l, a, q35_cd3);
        else if (!strcmp(l, "cd4"))
            cd_control(l, a, q35_cd4);
        else if (!strcmp(l, "net")) {
            if (!strcmp(a, "on") || !strcmp(a, "off"))
                q35_link(!strcmp(a, "on"));
            else
                fprintf(stderr, "control: usage: net on | net off\n");
        } else if (!strcmp(l, "watch")) { // watch NAME MS, before the input; lat after it waits for the end
            watch_ms = 1000, watch_t0 = 0;
            sscanf(a, "%31s %d", watch_name, &watch_ms);
            pthread_create(&watcher, 0, watch_thread, 0);
            usleep(30000);
            watch_t0 = host_ns();
        } else if (!strcmp(l, "lat")) {
            pthread_join(watcher, 0);
        } else if (!strcmp(l, "drag")) { // drag DX DY N: so many moves, 8 ms apart
            int x = 0, y = 0, n = 0;
            sscanf(a, "%d %d %d", &x, &y, &n);
            q35_drag(x, -y, n);
        } else if (!strcmp(l, "sound")) // sound FILE: the last 60 s that went to the Mac
            audio_save(a);
        else if (!strcmp(l, "front")) // over other apps' windows, without taking the keyboard
            window_front();
        else if (!strcmp(l, "show")) // the window, with the keyboard; it opens if it was still inside Essplode (SF_INSIDE)
            window_show();
        else if (!strcmp(l, "capture")) { // capture on|off: the mouse and keyboard, as a click in the window does
            if (!strcmp(a, "on") || !strcmp(a, "off"))
                window_capture(!strcmp(a, "on"));
            else
                fprintf(stderr, "usage: capture on|off\n");
        }
        else if (!strcmp(l, "mute")) { // mute on|off: silence the Mac output at runtime
            if (!strcmp(a, "on"))
                atomic_store(&audio_muted, 1);
            else if (!strcmp(a, "off"))
                atomic_store(&audio_muted, 0);
            else
                fprintf(stderr, "usage: mute on|off\n");
        }
        else if (!strcmp(l, "shot"))
            q35_shot(a);
        else if (!strcmp(l, "key"))
            for (char *t = strtok(a, " "); t; t = strtok(0, " "))
                if (*t == 0x2b) // +CODE: down, -CODE: up
                    q35_key(strtol(t + 1, 0, 16), 1), usleep(20000);
                else if (*t == 0x2d)
                    q35_key(strtol(t + 1, 0, 16), 0), usleep(20000);
                else
                    press(strtol(t, 0, 16));
        else if (!strcmp(l, "type"))
            type(a);
        else if (!strcmp(l, "mouse")) {
            int x = 0, y = 0, b = 0;
            sscanf(a, "%d %d %d", &x, &y, &b);
            q35_mouse(x, -y, 0, b);
        } else if (!strcmp(l, "wait"))
            usleep(atof(a) * 1e6);
        else if (!strcmp(l, "regs"))
            for (int k = 0; k < ncpu; k++, c = cpus[k < ncpu ? k : 0])
            fprintf(stderr, "control: rip %llx cpl %u mode %u rflags %llx cr3 %llx halted %d, %llu interpreted, %llu exceptions\n", c->rip, c->cpl, c->mode,
                    get_rflags(c), c->cr3, c->halted, c->ninterp, c->nexc);
        else if (!strcmp(l, "mem")) { // virtual, through the current tables; the CPU keeps running
            u64 va = strtoull(a, &a, 16);
            dump(c, va, strtoull(a, 0, 16));
        } else if (!strcmp(l, "code")) {
            for (int k = 0; k < 16; k++)
                fprintf(stderr, "%sr%d %llx%s", k % 8 ? "" : "control: ", k, c->r[k], k % 8 == 7 ? "\n" : " ");
            dump(c, c->rip - 64, 128);
            dump(c, c->r[RSP], 2048);
            pc_show();
        } else if (!strcmp(l, "size")) { // size W H [PERCENT]: as if the window had that size (200 percent: on a Retina screen)
            int w = 0, h = 0, pct = 100;
            sscanf(a, "%d %d %d", &w, &h, &pct);
            q35_native(w, h, pct);
        } else if (!strcmp(l, "point")) { // point X Y: as if the Mac's pointer were there
            int x = -1, y = 0;
            sscanf(a, "%d %d", &x, &y);
            q35_point(x, y);
        } else if (!strcmp(l, "drop") && !drop_off()) { // drop X Y PATH: as if PATH were dropped on the window there (X, Y: 0 to 65535 across it)
            int x = 0, y = 0, n = 0;
            if (sscanf(a, "%d %d %n", &x, &y, &n) >= 2 && n && a[n]) {
                const char *path = a + n;
                char *list = drop_stage(&path, 1), *msg;
                if (list && asprintf(&msg, "%d %d\n%s", x, y, list) >= 0)
                    guest_drop_set(msg), free(msg);
                else if (list) { // never announced: no DONE will come, so free the staged batch here
                    char id[8] = {0};
                    memcpy(id, list, 7);
                    drop_done(id);
                }
                free(list);
            }
        } else if (!strcmp(l, "dragout")) { // dragout X Y DIR: a drag from there out of the window, the files to DIR
            int x = 0, y = 0, n = 0;
            if (sscanf(a, "%d %d %n", &x, &y, &n) >= 2 && n && a[n])
                window_dragout(x, y, a + n);
        } else if (!strcmp(l, "status"))
            status(c);
        else if (!strcmp(l, "where")) {
            Pointer p = {0};
            int on = q35_pointer(&p); // the pointer's tip: virtio-gpu gives the picture's corner and its hotspot (0 for our Windows driver)
            // Our Windows driver gives what Windows does: the tip, or the corner once the mouse has moved with that picture.
            // The guest tools know how far the two are apart.
            int x = 0, y = 0;
            if (!p.hx && !p.hy)
                guest_cursor_hot(&x, &y);
            fprintf(stderr, "control: pointer %d %d\n", on ? p.x + p.hx : -1, p.y + p.hy);
            fprintf(stderr, "control: route %s hotspot %d %d\n", q35_pointer_route(), x, y);
        } else if (!strcmp(l, "sleep")) // the sleep button: Windows hibernates (see drv/cd/setup.cmd)
            pc_sleep_button();
        else if (!strcmp(l, "power")) // the power button: the guest shuts down
            pc_power_button();
        else if (!strcmp(l, "quit"))
            pc_stop(0), hv_kick();
        fflush(stderr);
    }
}
