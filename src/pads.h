// SPDX-License-Identifier: GPL-3.0-only
// Which game controller of the Mac is which of the guest's four. macOS lists a controller once for its cable and once for
// Bluetooth, and only one of the two sends anything. So the first one is plugged in at once, the others when they are used,
// and one that has been silent gives its place to another of its kind. If the silent one then speaks up, they were two after all.
#pragma once
#include <stdint.h>
#include <string.h>
#include "xhci.h"
typedef struct { const void *id, *before; int kind, heard, both, held; uint64_t last; } PadPlace;
enum { PAD_SILENT_MS = 2000 };
static inline int pads_find(const PadPlace *p, const void *id) {
    for (int i = 0; i < XHCI_PADS; i++)
        if (p[i].id == id) return i;
    return -1;
}
static inline int pads_add(PadPlace *p, const void *id, int kind) { // connected to the Mac: its place, -1 if it has to wait
    for (int i = 0; i < XHCI_PADS; i++)
        if (p[i].id) return -1;
    p[0] = (PadPlace){.id = id, .kind = kind};
    return 0;
}
static inline void pads_remove(PadPlace *p, const void *id) {
    for (int i = 0; i < XHCI_PADS; i++) {
        if (p[i].before == id) p[i].before = NULL;
        if (p[i].id == id) p[i] = (PadPlace){0};
    }
}
// Something changed on it; held: a button is down or a stick well off its middle (a resting stick trembles). Its place or -1.
static inline int pads_input(PadPlace *p, const void *id, int kind, int held, uint64_t ms) {
    int i = pads_find(p, id), two = 0;
    if (i >= 0) {
        if (held || p[i].held) p[i].heard = 1, p[i].last = ms;
        p[i].held = held;
        return i;
    }
    if (!held) return -1;
    for (int k = 0; k < XHCI_PADS; k++)
        if (p[k].id && p[k].before == id) two = p[k].both = 1, p[k].before = NULL;
    for (int k = 0; k < XHCI_PADS && !two; k++)
        if (p[k].id && (!p[k].heard || (p[k].kind == kind && !p[k].both && !p[k].held && ms - p[k].last > PAD_SILENT_MS))) {
            p[k] = (PadPlace){.id = id, .before = p[k].id, .kind = kind, .heard = 1, .held = 1, .last = ms};
            return k;
        }
    for (int k = 0; k < XHCI_PADS; k++)
        if (!p[k].id) {
            p[k] = (PadPlace){.id = id, .kind = kind, .heard = 1, .held = 1, .both = two, .last = ms};
            return k;
        }
    return -1;
}
void pads_start(void); // main thread
void pads_active(int on); // the app came to the front or left it: only then do its controllers reach the guest
void pads_control(const char *args); // the control command "pad"
