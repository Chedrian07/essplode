// SPDX-License-Identifier: GPL-3.0-only
// The Mac's half of Superfast's Windows graphics driver: runs its commands with Metal (render.m; drv/sfgpu.h says what they are).
#pragma once
#include "cpu.h"
#include "snap.h"
void render_init(CPU *c);
void render_reg(u32 off, u32 v);        // a register is written
void render_screen(u8 *p, u32 w, u32 h, u32 pitch); // where the picture shown goes; p: 0 for none
void render_vsync(void);
int render_irq(void);                   // 1: a message is due; clears that
void render_stats(void);
void render_drain(void);
void render_save(Snap *s);
void render_load(Snap *s);
