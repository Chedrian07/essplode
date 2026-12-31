// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"
enum { XHCI_REGS = 0x4000, XHCI_PORTS = 8, XHCI_PADS = 4, XHCI_SLOTS = 16 };
void xhci_reset(CPU *c);
void xhci_mmio(u32 off, void *b, int n, int wr);
void xhci_poll(void);
void xhci_irq(int on); // Q35 PCI interrupt
#include "snap.h"
void xhci_save(Snap *s);
int xhci_snap_ok(Snap *s); // 1 if s contains a valid "xhci2" v2 or legacy "xhci" record
int xhci_load(Snap *s); // 1 if restored ("xhci2" v2 or legacy "xhci"), 0 if missing/incompatible (state unchanged)
void xhci_pointer(int x, int y, int w, int h, int buttons, int wheel);
int xhci_tablet_active(void); // 1 when guest configured the virtual tablet and its interrupt IN endpoint is active
// A game controller, plugged into the guest as a wired Xbox 360 controller on port 5 + i. Any thread; pc_kick() after it.
typedef struct { unsigned short buttons; unsigned char lt, rt; short lx, ly, rx, ry; } XhciPad; // Y: up is positive
enum { PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_START = 0x10, PAD_BACK = 0x20, PAD_L3 = 0x40, PAD_R3 = 0x80,
       PAD_LB = 0x100, PAD_RB = 0x200, PAD_GUIDE = 0x400, PAD_A = 0x1000, PAD_B = 0x2000, PAD_X = 0x4000, PAD_Y = 0x8000 };
void xhci_pad(int i, int connected, const XhciPad *state); // state NULL: everything released
int xhci_pad_ready(int i); // 1 when the guest has a driver on it
// The same controllers on another host controller (uhci.c), under pc_lock.
struct UsbRequest;
int xhci_pad_present(int i);
void xhci_pad_reset(int i);
int xhci_pad_transfer(int i, struct UsbRequest *r); // 0: nothing to report yet
