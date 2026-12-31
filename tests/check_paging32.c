// SPDX-License-Identifier: GPL-3.0-only
// The page walks outside long mode (mmu.c): two-level with 4 MiB pages, and PAE. What guests use before 64-bit code.
#include "../src/mmu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int ncpu = 1;
static int bad;
static CPU *c;
static void is(const char *what, u64 va, int wr, int user, int fetch, int want, u64 pa) {
    u64 got = 0;
    int r = mmu_translate(c, va, wr, user, fetch, &got);
    if (r != want || (!r && got != pa))
        bad++, printf("check_paging32: %s: %x %llx, not %x %llx\n", what, r, got, want, pa);
}
int main(void) {
    c = calloc(1, E_SIZE);
    c->ram = calloc(1, 1 << 20), c->ramsize = 1 << 20;
    u32 *t = (u32 *)c->ram;
    c->cr0 = 1 | CR0_PG | CR0_WP, c->cr3 = 0x1000, c->cr4 = 16;
    t[0x400 + 0] = 0x2007, t[0x800 + 5] = 0x7003, t[0x800 + 6] = 0x8005; // 4 KiB pages: one for the kernel, one read-only
    t[0x400 + 0x200] = 0x00400083, t[0x400 + 1] = 0x800083 | 1 << 13;    // 4 MiB pages, one above 4 GiB
    is("small page", 0x5123, 0, 0, 0, 0, 0x7123);
    is("accessed only", 0, 0, 0, 0, 0x100, 0);
    if ((t[0x805] & 0x60) != 0x20) bad++, puts("check_paging32: a read must set A alone");
    is("write", 0x5123, 1, 0, 0, 0, 0x7123);
    if (!(t[0x805] & 0x40)) bad++, puts("check_paging32: a write must set D");
    is("user, kernel page", 0x5123, 0, 1, 0, 0x105, 0);
    is("read-only page", 0x6010, 1, 0, 0, 0x103, 0);
    c->cr0 &= ~(u64)CR0_WP;
    is("read-only page without WP", 0x6010, 1, 0, 0, 0, 0x8010);
    c->cr0 |= CR0_WP;
    is("4 MiB page", 0x80012345, 0, 0, 1, 0, 0x412345);
    is("PSE-36", 0x400010, 0, 0, 0, 0, 0x100800010);
    is("no directory entry", 0x90000000, 1, 0, 0, 0x102, 0);
    u64 *q = (u64 *)c->ram; // PAE
    c->cr4 = 32, c->cr3 = 0x3020, c->efer = EFER_NXE;
    q[0x604 + 2] = 0x4001, q[0x800 + 3] = 0x5003, q[0xa00 + 4] = 0x123456003 | PTE_NX, q[0x800 + 4] = 0x600083;
    is("PAE", 0x80604abc, 1, 0, 0, 0, 0x123456abc);
    is("PAE, no execute", 0x80604abc, 0, 0, 1, 0x111, 0);
    is("PAE 2 MiB page", 0x80812345, 1, 0, 1, 0, 0x612345);
    is("PAE, no pointer", 0x1000, 0, 0, 0, 0x100, 0);
    printf("check_paging32: %d mismatches\n", bad);
    return bad != 0;
}
