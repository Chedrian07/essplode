// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <limits.h>
#include "q35.h"
#include "snap.h"
#include "vp.h"

typedef struct {
    u64 low, high, disk_size, inode, modified, modified_ns, frozen;
    u64 pm_ticks;
    struct Partition partition;
    u32 version, cores, config, devices;
    char disk[PATH_MAX], vars[PATH_MAX];
} Machine;

#define DEVICE(name) \
    extern void name##_save(Snap *) __attribute__((weak)); \
    extern void name##_load(Snap *) __attribute__((weak))
DEVICE(pc);
DEVICE(q35);
DEVICE(hda);
DEVICE(net);
DEVICE(guest);
DEVICE(gpu);
DEVICE(render); // our Windows display driver's 3D ring and resources (src/render.m), on the display device: always there
#undef DEVICE

void suspend_init(const Q35 *config, int linux_guest, u8 *test_device, const char *restore);
int suspend_memory(Snap *s, int reading, int high);
const char *suspend_restore_path(void); // the -r file this machine was resumed from, or NULL
int pc_freeze(void);
void pc_thaw(void);
int guest_pause_tx(int pause);
void pc_serial_pause(int pause);
void q35_pause(int pause);
void hda_pause_output(int pause);
void render_pause(int pause);
void gpu_drain(void);
void window_pause_display(int pause);
void dav_pause(int pause);
