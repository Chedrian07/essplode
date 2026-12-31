// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "cpu.h"

// Interrupts and synthetic MSRs live outside CPU, but belong to the virtual processor.
struct Ap {
    u32 id, tpr, ldr, dfr, svr, esr, icr, icr2, lvt[6], tmict, tdcr; // lvt: timer, thermal, perf, LINT0, LINT1, error
    u32 isr[8], tmr[8], irr[8]; // tmr and irr: any thread
    u64 start, due, tscdl; // timer, in host_ns; due 0: stopped
    int init, sipi, nmi, parked; // messages; parked: waits for a SIPI. sipi: 0x100 | vector
} __attribute__((aligned(128)));
struct Partition {
    u64 boot, os, call, tsc;
    u32 seq;
};
struct Stimer {
    u64 config, count, due, pending;
};
struct Synic {
    u64 control, siefp, simp, sint[16];
    struct Stimer timer[4];
    u32 auto_eoi[8];
    int eom;
};
typedef struct {
    struct Ap ap;
    struct Synic synic;
} VpState;
void pc_vp_get(int id, VpState *v, struct Partition *part);
void pc_vp_set(int id, const VpState *v, const struct Partition *part);
void pc_vp_rebase(u64 elapsed);
