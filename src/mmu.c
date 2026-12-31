// SPDX-License-Identifier: GPL-3.0-only
// Host side of the MMU: translation for the interpreter, and which parts of the mirror a guest's table switch keeps.
//
// The mirror behaves like a TLB with PCIDs. The upper half is one tree for all address spaces: it holds global pages,
// and others only until the next CR3 write. Each PCID in use has its own lower-half tree and ASID.
#include "space.h"
#include <string.h>
#include <stdlib.h>

void (*mmu_on_flush)(CPU *, int);
void (*mmu_on_invlpg)(CPU *, u64);
void (*mmu_on_write)(CPU *, u64, int);
void (*mmu_written)(void);
void (*mmu_waiting)(void);

/* The walks outside long mode: 32-bit entries with 4 MiB pages (CR4.PSE), or PAE. Only the interpreter runs that code, and
   it keeps no translations, so nothing is recorded for the mirror. */
static int walk32(CPU *c, u32 va, int wr, int user, int fetch, u64 *pa) {
    int pae = c->cr4 >> 5 & 1, n = pae ? 8 : 4, err = 0x100 | wr << 1 | user << 2 | (fetch && pae && c->efer & EFER_NXE ? 16 : 0);
    int w = 1, u = 1, nx = 0, l = 1;
    u64 t = c->cr3 & 0xfffff000, e = 0;
    if (pae) {
        t = (c->cr3 & 0xffffffe0) + (va >> 30) * 8;
        if (!is_mem(c, t) || !((e = *(u64 *)(c->ram + t)) & PTE_P))
            return err;
        t = e & PTE_PA;
    }
    for (;; l--) {
        int shift = pae ? 12 + 9 * l : 12 + 10 * l;
        u64 at = t + (va >> shift & (pae ? 511 : 1023)) * n;
        if (!is_mem(c, at))
            return err;
        e = 0;
        memcpy(&e, c->ram + at, n);
        if (!(e & PTE_P))
            return err;
        w &= e >> 1 & 1, u &= e >> 2 & 1, nx |= pae && c->efer & EFER_NXE ? e >> 63 : 0;
        int last = !l || (e & PTE_PS && (pae || c->cr4 & 16));
        if (last && ((user && !u) || (fetch && nx) || (wr && !w && (user || c->cr0 & CR0_WP))))
            return err | 1;
        u32 need = PTE_A | (last && wr ? PTE_D : 0);
        if ((e & need) != need)
            __atomic_fetch_or((u32 *)(c->ram + at), need, __ATOMIC_SEQ_CST);
        if (last) {
            u64 mask = (1ull << shift) - 1, base = e & PTE_PA & ~mask;
            if (l && !pae) // PSE-36
                base = (e & 0xffc00000) | (e >> 13 & 0xff) << 32;
            *pa = base | (va & mask);
            return 0;
        }
        t = e & PTE_PA;
    }
}

_Thread_local int mmu_local; // code came from an upper-half page that is not global
int mmu_translate(CPU *c, u64 va, int wr, int user, int fetch, u64 *pa) {
    Walk w;
    if (!canonical(va))
        return 0x200;
    if (c->cr0 & CR0_PG && !(c->efer & 0x400))
        return walk32(c, (u32)va, wr, user, fetch, pa);
    int r = x86_walk(c, va, wr, user, fetch, &w);
    if (fetch && !r && va >> 63 && !w.g)
        mmu_local = 1;
    if (fetch && !r)
        rec_add(c, va, &w, REC_CODE);
    if (!r)
        *pa = w.pa;
    return r == 0x400 ? 0x108 | wr << 1 | user << 2 : r;
}

void mmu_set_cpl(CPU *c) { set_ctx(c); }
/* 8 bits on an M3 Max, whatever TCR_EL1.AS asks for, so numbers 256 apart would share translations. */
u32 mmu_asids = 65536;
void mmu_reset(CPU *c) {
    c->asids = 32768 / ncpu; // each core has its own
    c->asid8 = mmu_asids < 65536;
    if (!c->next_asid)
        c->next_asid = 1;
    int kind = 1, pcid = c->cr4 >> 17 & 1 ? c->cr3 & 0xfff : 0;
    c->pool_next = E_POOL + (SLOTS + 1) * 4096;
    c->pool_end = E_SIZE;
    c->pool_free = 0;
    c->root[1] = E_POOL + SLOTS * 4096;
    memset(TAB(c->root[1]), 0, 4096);
    c->ttbr1 = c->eng_ipa + c->root[1];
    for (int s = 0; s < SLOTS; s++) {
        c->slots[s].root = E_POOL + s * 4096;
        c->slots[s].pcid = -1;
        u64 *r = TAB(c->slots[s].root);
        memset(r, 0, 4096);
        r[256] = (c->eng_ipa + E_TTB) | 3; // the engine
        r[384] = (c->eng_ipa + E_TTB + 4096) | 3; // physical memory
    }
    for (int s = 0; s <= SLOTS; s++)
        rec_clear(RECS(s)), REGS(s)->n = REGS(s)->full = 0;
    c->ntlbi = ~0ull;
    c->slots[0].pcid = pcid;
    c->slots[0].cr3 = c->cr3;
    if (fresh_asid(c, 0)) {
        c->next_asid = 1;
        kind = 4;
        fresh_asid(c, 0);
    }
    activate(c, 0);
    if (mmu_on_flush)
        mmu_on_flush(c, kind);
}
/* New lower-half contexts for the current address space, whose translations stay. */
void mmu_new_context(CPU *c) {
    if (fresh_asid(c, c->slot)) {
        mmu_reset(c);
        return;
    }
    activate(c, c->slot);
    if (mmu_on_flush)
        mmu_on_flush(c, 0);
}
/* INVPCID. Another PCID's slot is forgotten, so that a switch to it checks everything again;
   the current one is checked as a MOV to CR3 without the no-flush bit would. */
void mmu_invpcid(CPU *c, int type, int pcid, u64 va) {
    if (type == 2) { // including global pages, which rec_add deliberately skips
        mmu_reset(c);
        return;
    }
    int cur = c->cr4 >> 17 & 1 ? c->cr3 & 0xfff : 0;
    if (!type && (pcid == cur || va >> 63)) {
        mmu_invlpg(c, va); // the upper half is the same in every slot
        if (pcid == cur)
            return;
    }
    for (int s = 0; s < SLOTS; s++)
        if (s != c->slot && c->slots[s].pcid >= 0 && (type == 3 || c->slots[s].pcid == pcid))
            c->slots[s].pcid = -1;
    if (type == 3 || (type == 1 && pcid == cur))
        mmu_cr3(c, c->cr3);
}
void mmu_cr3(CPU *c, u64 v) {
    int local = space_switch(c, v);
    if (local < 0) {
        c->cr3 = v & ~(1ull << 63);
        mmu_reset(c);
    } else if (mmu_on_flush)
        mmu_on_flush(c, local ? 3 : 0);
}
/* Did code run from this page, which is not a global one, in the current address space? */
int mmu_code_at(CPU *c, u64 va) {
    Recs *q = RECS(va >> 63 ? SLOTS : c->slot);
    u32 at;
    Rec *r = rec_find(q, va, &at);
    return q->full || q->stale || q->big || (r && r->key & REC_CODE && !(r->key & REC_DEAD));
}
void mmu_invlpg(CPU *c, u64 va) {
    if (!canonical(va))
        return;
    static int dbg = -1;
    if (dbg < 0)
        dbg = getenv("MMUDBG") ? atoi(getenv("MMUDBG")) : 0;
    if (dbg & 32) {
        mmu_reset(c);
        return;
    }
    u64 *e = leaf(c, va);
    if (e)
        *e = 0;
    if (c->ntlbi < 32)
        c->tlbi[c->ntlbi++] = va << 8 >> 20; // tlbi vaae1: VA[55:12]
    else
        c->ntlbi = ~0ull;
    if (mmu_on_invlpg)
        mmu_on_invlpg(c, va);
}
