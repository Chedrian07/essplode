// SPDX-License-Identifier: GPL-3.0-only
// Translated blocks and the links between them: one copy of the code for the host (jit.c) and one that runs inside the
// VM (vmfault.c). The tables lie in the shared cache; the pointers in them are the host's, and the VM converts them to
// SHV where it executes.
#pragma once
#include "mmu.h"
#define L_FN static inline __attribute__((always_inline))
#define MAXBLOCKS 0x600000u
#define MAXLINKS 0x1400000u
#define HASH_BITS 22
#define HASH (1u << HASH_BITS)
#define MAXLOCLINKS 65536u
#define MAXMAPS (1u << 27)
#define AREA_CHUNKS 516u
#define MAXCHUNKS (AREA_CHUNKS * NAREAS)

// There are millions of these three, so they are packed: they, more than the code, are what a machine costs beside its RAM.
typedef struct {
    u32 arm : 18; // instructions from the block's start
    u32 rip : 12; // offset from the block's page
    u32 cinv : 2; // bit 0: NZCV.C = !CF here; bit 1: no in-VM #PF (fused stack run)
} Map;
#define MAP_NO_PF 2
typedef struct Block {
    u64 va;
    u64 pa0 : 40;
    u8 dead, in_lock, mode;     // the first two are changed by other cores, so they are bytes of their own
    u32 pa1p;                   // BPA1: the second page of an instruction that crosses, or ~0
    u32 codew;                  // BCODE: words from the start of the shared cache
    u32 map;                    // index into maps[]
    u32 in;                     // links that jump here (index + 1)
    u32 hnext, pnext;           // hash chain, page chain (index + 1)
    u16 ncode, nmap;
    u32 lo : 13, hi : 13;       // the guest bytes it was made from, as offsets in pa0's page
    u32 cpl : 2, env : 3, reloc : 1; // va retains the original address for diagnostics
} Block;
typedef struct {
    u64 target;               // page offset for a relocatable source
    u32 slotw : 28;           // LSLOT: the B or BL to patch, in words from the start of the shared cache
    u32 far_ : 1, kern : 1, reloc : 1; // to another page; in the upper half
    u32 orig;
    u32 to, next;             // the block it is linked to and that block's chain (index + 1)
    u32 knext;                // upper-half links to other pages that are in use, by target page (index + 1)
    u32 prev;                 // the link before it in that chain (index + 1), 0: first
} Link;
_Static_assert(sizeof(Map) == 4 && sizeof(Block) == 48 && offsetof(Block, dead) == 13 && offsetof(Block, pa1p) == 16, "packed");
_Static_assert(S_CEND(NAREAS - 1) <= 4ull << 28, "slotw");
_Static_assert(sizeof(Link) == 32 && offsetof(Link, target) == 0 && SHV + S_LNK == 0x80085f000000, "_vm_far in vm.S knows these");
typedef struct { u32 lo, hi, blk, nblk; } ChunkSh; // code, block list, and their counts: offsets in SH_BASE
typedef struct { u32 n[NAREAS]; ChunkSh c[MAXCHUNKS]; } ChunksSh;
#define S_MAP (S_LNK + (u64)MAXLINKS * sizeof(Link))
#define S_CHUNK (S_MAP + (u64)MAXMAPS * sizeof(Map))
#define S_CBLK ((S_CHUNK + sizeof(ChunksSh) + 4095) & ~4095ull)
#define CBLK_WORDS ((u32)((S_KL - S_CBLK) / 4))
_Static_assert(MAXBLOCKS * sizeof(Block) <= S_LNK - S_BLK && MAXLINKS * sizeof(Link) <= S_KL - S_LNK &&
               HASH * 4 <= S_BLK - S_HASH && S_CHUNK >= S_MAP + (u64)MAXMAPS * sizeof(Map) && S_CBLK >= S_CHUNK + sizeof(ChunksSh) &&
               S_CBLK + (u64)MAXBLOCKS * 16 + MAXCHUNKS * 64 * 4 <= S_KL && S_KL + 4096 * 4 <= S_KL_LOCK, "shared cache layout");
#ifdef IN_VM
#define SH_BASE ((u8 *)SHV)
#else
#include <libkern/OSCacheControl.h>
extern u8 *sh_mem;
#define SH_BASE sh_mem
#endif
// The host's addresses, in the VM too (it converts them where it needs its own); there they need a CPU *c in scope.
#ifdef IN_VM
#define CODE_AT(w) ((u32 *)(c->sh_host + (u64)(w) * 4))
#else
#define CODE_AT(w) ((u32 *)sh_mem + (w))
#define CODE_W(at) ((u32)((const u32 *)(at) - (const u32 *)sh_mem))
#endif
#define BCODE(b) CODE_AT((b)->codew)
#define LSLOT(l) CODE_AT((l)->slotw)
#define BPA1(b) ((b)->pa1p == ~0u ? ~0ull : (u64)(b)->pa1p << 12)
#define PA1P(pa) ((pa) == ~0ull ? ~0u : (u32)((pa) >> 12))
#define BLOCKS ((Block *)(SH_BASE + S_BLK))
#define LINKS ((Link *)(SH_BASE + S_LNK))
#define HASHT ((u32 *)(SH_BASE + S_HASH))
#define KLINKS ((u32 *)(SH_BASE + S_KL))
#define KLINK_LOCK ((u8 *)(SH_BASE + S_KL_LOCK))
#define VPN_CODE ((u32 *)(SH_BASE + S_VPN))
#define PA_CODE ((u32 *)(SH_BASE + S_PA))
// Sticky candidates, one bit per source link. Host and VM can patch different
// links in the same word concurrently. Eviction rechecks to under the barrier.
#define S_CROSS (S_PA + (1u << 21))
#define CROSS_LINKS ((u64 *)(SH_BASE + S_CROSS))
_Static_assert(S_CROSS + MAXLINKS / 8 <= S_END && MAXLINKS % (64 * NAREAS) == 0, "cross-area link bitmap");
L_FN void note_cross(Link *l, Block *b) {
    u32 i = l - LINKS;
    if (i / (MAXLINKS / NAREAS) != (u32)(b - BLOCKS) / (MAXBLOCKS / NAREAS))
        __atomic_fetch_or(&CROSS_LINKS[i / 64], 1ull << (i % 64), __ATOMIC_RELAXED);
}
#define MAPS ((Map *)(SH_BASE + S_MAP))
#define CHUNKS ((ChunksSh *)(SH_BASE + S_CHUNK))
#define CBLK ((u32 *)(SH_BASE + S_CBLK))
L_FN Block *block_at_off(CPU *c, u32 off) { // the block whose code contains this offset in the shared cache
    u32 area = off / AREA_SIZE;
    if (area >= NAREAS)
        return 0;
    ChunkSh *base = CHUNKS->c + area * AREA_CHUNKS;
    u32 n = __atomic_load_n(&CHUNKS->n[area], __ATOMIC_ACQUIRE);
    if (!n)
        return 0;
    u32 l = 0, r = n;
    while (l < r) {
        u32 m = (l + r) / 2;
        if (base[m].lo <= off)
            l = m + 1;
        else
            r = m;
    }
    if (!l)
        return 0;
    ChunkSh *ch = &base[l - 1];
    if (off >= ch->hi)
        return 0;
    u32 nb = __atomic_load_n(&ch->nblk, __ATOMIC_ACQUIRE), bo = __atomic_load_n(&ch->blk, __ATOMIC_ACQUIRE);
    if (!nb || !bo)
        return 0;
    u32 *v = (u32 *)(SH_BASE + bo);
    l = 0, r = nb;
    while (l < r) {
        u32 m = (l + r) / 2;
        Block *b = &BLOCKS[v[m]];
        u32 cod = (u32)((u64)BCODE(b) - c->sh_host);
        if (cod <= off)
            l = m + 1;
        else
            r = m;
    }
    if (!l)
        return 0;
    Block *b = &BLOCKS[v[l - 1]];
    u32 cod = (u32)((u64)BCODE(b) - c->sh_host);
    return off >= cod && off < cod + b->ncode * 4 ? b : 0;
}

L_FN int pa_has_code(u64 pa) { return PA_CODE[pa >> 17] >> (pa >> 12 & 31) & 1; }

L_FN u32 hidx(u64 va, u64 pa, int cpl) {
    return (u32)((va + cpl * 5 ^ va >> 12 ^ pa >> 7 ^ pa >> 21) * 0x9E3779B1u) >> (32 - HASH_BITS);
}
/* A block that may run at any address (reloc) is filed by its physical address alone, every other one by its virtual
 * address too: Linux gives each new process other addresses, so the copies of one piece of code would pile up in one chain. */
L_FN u32 block_hash(u64 va, u64 pa, int cpl, int reloc) { return hidx(reloc ? pa : va, pa, cpl); }
L_FN int may_reloc(CPU *c, int cpl, int mode) { return cpl == 3 && mode == 8 && c->reloc_enabled; } // look for reloc blocks first
L_FN int matches_va(const Block *b, u64 va) {
    return b->va == va || (b->reloc && !((b->va ^ va) & 4095));
}
L_FN u64 block_page(const Block *b, u64 x24) {
    return (b->reloc ? x24 : b->va) & ~4095ull;
}
L_FN void mark_vpn(u64 va) {
    u32 ix = VPN_IX(va), bit = 1u << (ix & 31);
    if (!(__atomic_load_n(&VPN_CODE[ix >> 5], __ATOMIC_RELAXED) & bit))
        __atomic_fetch_or(&VPN_CODE[ix >> 5], bit, __ATOMIC_RELAXED);
}
L_FN int code_vpn(u64 va) {
    u32 ix = VPN_IX(va);
    return __atomic_load_n(&VPN_CODE[ix >> 5], __ATOMIC_RELAXED) >> (ix & 31) & 1;
}
// A patched slot in shared code must work at every alias of its source.
L_FN int can_patch(Link *l, Block *b) {
    return !l->reloc || b->reloc;
}
L_FN u32 vhash(u64 va) { return (va >> 12 ^ va >> 24) & 4095; }
L_FN int klink_trylock(u32 h) {
    for (int k = 0; k < 5; k++) {
        if (!__atomic_exchange_n(&KLINK_LOCK[h], 1, __ATOMIC_ACQUIRE))
            return 1;
        if (k < 4)
            __asm__ volatile("yield");
    }
    return 0;
}
L_FN void klink_lock(u32 h) {
    while (__atomic_exchange_n(&KLINK_LOCK[h], 1, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
}
L_FN void klink_unlock(u32 h) { __atomic_store_n(&KLINK_LOCK[h], 0, __ATOMIC_RELEASE); }
/* What a block's code depends on besides its mode. Without FEAT_AFP also how MXCSR treats denormals: 0 not at all, 1 FTZ and DAZ,
 * which FPCR.FZ does, 2 one of them, which the code checks for. With CR0.EM or TS no SSE is translated, so the three share a number. */
L_FN int fp_kind(u32 mxcsr) { return (mxcsr & 0x8040) == 0x8040 ? 1 : mxcsr & 0x8040 ? 2 : 0; }
L_FN int block_env(CPU *c) {
    return (c->cr4 >> 2 & 1) | (!c->no_afp ? c->cr0 >> 1 & 6 : c->cr0 & 12 ? 6 : fp_kind(c->mxcsr) << 1);
}
L_FN int branch_fits(const u32 *at, const u32 *to) {
    s64 d = to - at;
    return d >= -(1 << 25) && d < (1 << 25);
}
#ifdef IN_VM
#define XW(a) ((u32 *)((u64)(a) - c->sh_host + SHV_ALIAS))
L_FN void xflush(CPU *c, u32 *a) {
    u64 al = (u64)a - c->sh_host + SHV_ALIAS, va = (u64)a - c->sh_host + SHV, ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    u64 d = 4ull << (ctr >> 16 & 15), i = 4ull << (ctr & 15);
    __asm__ volatile("dc cvau, %0\n dsb ish\n ic ivau, %1\n dsb ish\n isb" ::"r"(al & ~(d - 1)), "r"(va & ~(i - 1)) : "memory");
}
/* Before a branch in old code leads to block b. Cores that take it run no ISB, and what the Mac flushed when it wrote b may still be
 * in them, but not what is flushed in here. */
L_FN void flush_block(CPU *c, Block *b) {
    u64 off = (u64)BCODE(b) - c->sh_host, end = off + b->ncode * 4, ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    u64 d = 4ull << (ctr >> 16 & 15), i = 4ull << (ctr & 15);
    for (u64 a = off & ~(d - 1); a < end; a += d)
        __asm__ volatile("dc cvau, %0" ::"r"(SHV_ALIAS + a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    for (u64 a = off & ~(i - 1); a < end; a += i)
        __asm__ volatile("ic ivau, %0" ::"r"(SHV + a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
}
#else
#define XW(a) (a)
L_FN void xflush(CPU *c, u32 *a) {
    (void)c;
    sys_icache_invalidate(a, 4);
}
#endif
L_FN void br_to(CPU *c, u32 *at, const u32 *to) { // the branch at `at` goes to `to`
    s64 d = to - at;
    u32 o = __atomic_load_n(XW(at), __ATOMIC_RELAXED);
    o = (o & 0xfc000000u) | ((u32)d & 0x3ffffffu);
    __atomic_store_n(XW(at), o, __ATOMIC_RELEASE);
    xflush(c, at);
}
#ifndef IN_VM
L_FN void in_lock(Block *b) {
    while (__atomic_exchange_n(&b->in_lock, 1, __ATOMIC_ACQUIRE))
        __builtin_arm_yield();
}
L_FN void in_unlock(Block *b) { __atomic_store_n(&b->in_lock, 0, __ATOMIC_RELEASE); }
L_FN void setw(u32 *at, u32 w) { // never a block's first word, which is its NOP: kill_block's trap stays
    __atomic_store_n(at, w, __ATOMIC_RELEASE);
    sys_icache_invalidate(at, 4);
}
// Caller holds the incoming-list lock or has stopped all cores.
L_FN void detach_link(CPU *c, Block *b, Link *l) {
    (void)c;
    if (l->prev)
        LINKS[l->prev - 1].next = l->next;
    else
        b->in = l->next;
    if (l->next)
        LINKS[l->next - 1].prev = l->prev;
}
L_FN void unlink1(CPU *c, Link *l) {
    u32 to;
    while ((to = __atomic_load_n(&l->to, __ATOMIC_ACQUIRE)) == ~0u)
        __asm__ volatile("yield");
    if (!to)
        return;
    Block *b = &BLOCKS[to - 1];
    in_lock(b);
    detach_link(c, b, l);
    in_unlock(b);
    setw(LSLOT(l), l->orig);
    l->next = l->prev = 0;
    __atomic_store_n(&l->to, 0, __ATOMIC_RELEASE);
}
L_FN int link_to(CPU *c, Link *l, Block *b) {
    if (!can_patch(l, b) || !branch_fits(LSLOT(l), BCODE(b))) // keep the original runtime lookup
        return 0;
    int kfar = l->kern && l->far_;
    if (kfar)
        klink_lock(vhash(l->target));
    u32 zero = 0;
    if (!__atomic_compare_exchange_n(&l->to, &zero, ~0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        if (kfar)
            klink_unlock(vhash(l->target));
        return 0;
    }
    in_lock(b);
    if (__atomic_load_n(&b->dead, __ATOMIC_ACQUIRE)) {
        in_unlock(b);
        __atomic_store_n(&l->to, 0, __ATOMIC_RELEASE);
        if (kfar)
            klink_unlock(vhash(l->target));
        return 0;
    }
    l->next = b->in, l->prev = 0;
    if (b->in)
        LINKS[b->in - 1].prev = l - LINKS + 1;
    b->in = l - LINKS + 1;
    if (kfar && !l->knext) { // the chain ends with ~0, so that 0 means: in none
        u32 *h = &KLINKS[vhash(l->target)];
        l->knext = *h ? *h : ~0u;
        *h = l - LINKS + 1;
    }
    note_cross(l, b);
    br_to(c, LSLOT(l), BCODE(b));
    __atomic_store_n(&l->to, (u32)(b - BLOCKS) + 1, __ATOMIC_RELEASE);
    in_unlock(b);
    if (kfar)
        klink_unlock(vhash(l->target));
    return 1;
}
#endif
/* Upper-half code that is not global: what leads there lasts until the next CR3 write. */
L_FN void local_moved(CPU *c) {
    c->nloclinks = 0;
    u64 *j = (u64 *)((u8 *)c + E_JC);
    for (u32 k = 0; k < c->nlocal; k++)
        if (j[c->local[k] * 2] >> 63)
            j[c->local[k] * 2] = ~0ull;
    c->nlocal = 0;
}
