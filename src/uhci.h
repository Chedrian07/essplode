// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"
#include "snap.h"
// Two old USB 1.1 controllers (Intel's UHCI, as in ICH9) with two ports each, for the Mac's game controllers in Windows
// Vista and 7, which have no driver for the xHCI controller but have one for these and for the Xbox 360 controller.
enum { UHCI_N = 2, UHCI_PORTS = 2, UHCI_REGS = 32 };
void uhci_reset(CPU *c);
u32 uhci_io(int k, u32 reg, int n, int wr, u32 v);
u64 uhci_poll(int k, int master); // runs the frames that are due; master: the guest lets it use memory. Returns when to call again (host_ns), 0 for never
void uhci_irq(int k, int on); // Q35 PCI interrupt
void uhci_save(Snap *s);
int uhci_load(Snap *s); // 1 if restored
