// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "q35.h"

enum { VGPU_BAR_SIZE = 0x4000 }; // 16 KiB single memory BAR (BAR4)

void vgpu_reset(CPU *c);
void vgpu_mmio(u32 off, void *b, int n, int wr);
void vgpu_poll(void);
void vgpu_notify_display(void); // safe from any thread (sets atomic flag)
void vgpu_msix_check(void);     // flush pending PBA bits when MSI-X config changes
int vgpu_screen(Screen *s);     // 1 if active flushed scanout
int vgpu_pointer(Pointer *p, int *hot_x, int *hot_y); // 1 if cursor visible
int vgpu_follows(void);         // 1 once guest driver sets DRIVER_OK
typedef struct Snap Snap;
void vgpu_save(Snap *s);        // suspend: every virtio and resource state, pixels included (CPUs stopped)
void vgpu_load(Snap *s);        // resume: checks every field as if a guest had written it; bad records are dropped

// Callbacks implemented by q35.c (or test harnesses)
void vgpu_irq(int on);
void vgpu_msi(u64 addr, u32 data);
int vgpu_msix_state(void);      // bit 0: MSI-X enabled, bit 1: Function Mask
void vgpu_display_size(int *w, int *h);
int vgpu_edid(u8 e[128]);
