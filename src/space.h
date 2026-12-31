// SPDX-License-Identifier: GPL-3.0-only
// The address spaces' mirrors, and the switch between them: compiled for the host (mmu.c) and for the VM (vmfault.c).
#pragma once
#include "mmu.h"
#define S_FN static inline __attribute__((always_inline))
#ifdef IN_VM
#define S_NOINL static __attribute__((noinline, section("__TEXT,__vmrt,regular,pure_instructions")))
#else
#define S_NOINL static
#endif

S_FN void set_ctx(CPU *c) {
    c->ctx = c->ctxs[c->cpl == 3] | (u64)(c->cpl == 3 && c->mode == 4) << 47; // 32-bit code has its own
}
S_FN void activate(CPU *c, int s) {
    c->slot = s;
    c->slots[s].used = ++c->slot_clock;
    c->root[0] = c->slots[s].root;
    _Static_assert(MAXCPU * SLOTS <= 256, "an 8-bit ASID for every slot");
    c->ttbr0 = (c->eng_ipa + c->slots[s].root) | (u64)(c->asid8 ? c->id * SLOTS + s : c->slots[s].asid) << 48;
    for (int k = 0; k < 2; k++) { // the JIT's context: the ASID and the privilege, and a hash to spread the jump cache
        u64 id = c->slots[s].asid * 2 + k;
        c->ctxs[k] = id << 48 | (id * 0x9E35 & 0xfff0);
    }
    set_ctx(c);
}
S_FN void put_table(CPU *c, u64 *t) {
    t[0] = c->pool_free;
    c->pool_free = (u8 *)t - (u8 *)c;
}
S_NOINL void drop(CPU *c, u64 *t, int level, int n) { // frees what t's first n entries point to, and clears them
    for (int k = 0; k < n; k++) {
        u64 e = t[k];
        if (!e)
            continue;
        t[k] = 0;
        if (level && (e & 3) == 3) {
            u64 *s = TAB((e & PTE_PA) - c->eng_ipa);
            if (level > 1)
                drop(c, s, level - 1, 512);
            put_table(c, s);
        }
    }
}
S_FN int fresh_asid(CPU *c, int s) { // 1: the numbers start again
    if (c->next_asid >= c->asids)
        return 1;
    c->slots[s].asid = c->id * c->asids + c->next_asid++;
    if (c->asid8)
        c->ntlbi = ~0ull;
    c->low0[s] = 0, RECS(s)->stale = RECS(s)->big = 0; // no code is known in the new context
    return 0;
}
S_FN void rec_clear(Recs *q) {
    if (q->n)
        for (u64 *p = (u64 *)q->ix, *e = p + sizeof q->ix / 8; p < e; p += 8)
            p[0] = p[1] = p[2] = p[3] = p[4] = p[5] = p[6] = p[7] = 0;
    q->n = q->full = q->stale = q->big = 0;
}
S_FN u64 *leaf(CPU *c, u64 va) {
    u64 *t = TAB(c->root[va >> 63]);
    if (!(t = tab_next(c, t + (va >> 39 & 511), 0)) || !(t = tab_next(c, t + (va >> 30 & 511), 0)))
        return 0;
    u64 *e = t + (va >> 21 & 511);
    return (*e & 3) == 3 ? tab_next(c, e, 0) + (va >> 12 & 511) : e;
}
S_FN void drop_page(CPU *c, u64 va) {
    u64 *e = leaf(c, va);
    if (!e || !*e)
        return;
    *e = 0;
    if (c->ntlbi < 32)
        c->tlbi[c->ntlbi++] = va << 8 >> 20; // tlbi vaae1: VA[55:12]
    else
        c->ntlbi = ~0ull;
}
S_FN void drop_entry(CPU *c, u64 *e, u64 va) {
    *(volatile u64 *)e = 0;
    if (c->ntlbi < 32)
        c->tlbi[c->ntlbi++] = va << 8 >> 20; // tlbi vaae1: VA[55:12]
    else
        c->ntlbi = ~0ull;
}
/* Does a leaf of the mirror still give what the guest's entry g allows? up: what the levels above allow, as in g. A dirty
 * bit set since then would let it allow more, but the entry goes: another core wrote there, so this one may too. */
#define ON(g) (((g) & (PTE_P | PTE_A | bad)) == (PTE_P | PTE_A)) // present, accessed, and no reserved bit
S_FN int same_leaf(u64 a, u64 g, u64 up, u64 mask, u64 bad) {
    u64 w = g & up & PTE_W && g & PTE_D, u = g & up & PTE_U;
    return !((a ^ g) & mask) && ON(g) && (a & (A_EL0 | A_RO)) == (u ? A_EL0 : 0) + (w ? 0 : A_RO);
}
/* Drops the data translations that the guest's tables no longer give: the mirror's entries hold all there is to compare. */
S_NOINL void reg_check(CPU *c, Regs *q) {
    u64 gib = ~0ull, dir = 0, huge = 0, up = 0, bad = c->efer & EFER_NXE ? 0 : PTE_NX;
    u32 lines = 0, stay = 0;
    for (u32 k = 0; k < q->n;) {
        u64 va = (u64)((s64)((u64)q->va[k] << 37) >> 16), *e = TAB(q->at[k]), a = *e, left = 0;
        if (va >> 30 != gib) { // down to the level 2 table, or a 1 GiB page
            u64 t = c->cr3 & PTE_PA, g;
            gib = va >> 30, dir = huge = 0, up = PTE_W | PTE_U;
            if (is_mem(c, t) && (g = ((volatile u64_ *)RAM(t))[va >> 39 & 511], ON(g))) {
                up &= g, t = g & PTE_PA;
                if (is_mem(c, t) && (g = ((volatile u64_ *)RAM(t))[va >> 30 & 511], ON(g))) {
                    if (g & PTE_PS)
                        huge = g;
                    else
                        up &= g, dir = is_mem(c, g & PTE_PA) ? g & PTE_PA : 0;
                }
            }
        }
        u64 d = dir ? ((volatile u64_ *)RAM(dir))[va >> 21 & 511] : 0;
        c->nwalked++;
        if ((a & 3) == 1 && a & A_NG) {
            left = huge ? same_leaf(a, (huge & ~(PTE_PA & 0x3fffffff)) | (va & 0x3fe00000), up, PTE_PA, bad) :
                   d & PTE_PS && same_leaf(a, d, up, PTE_PA & ~0x1fffffull, bad);
            if (!left)
                drop_entry(c, e, va);
        } else if ((a & 3) == 3) {
            u64 *s = TAB((a & PTE_PA) - c->eng_ipa), t = d & PTE_PA, up1 = up & d;
            volatile u64_ *g = ON(d) && !(d & PTE_PS) && is_mem(c, t) ? (volatile u64_ *)RAM(t) : 0;
            for (u64 m = q->lines[k]; m; m &= m - 1) {
                u32 n = (u32)__builtin_ctzll(m) * 8, kept = 0;
                lines++;
                for (u32 i = n; i < n + 8; i++) {
                    u64 x = s[i];
                    if (!x || !(x & A_NG)) // the upper half has global pages too, which only INVLPG forgets
                        continue;
                    if (g && same_leaf(x, g[i], up1, PTE_PA, bad))
                        kept = 1;
                    else
                        drop_entry(c, &s[i], va + i * 4096ull);
                }
                left |= kept ? m & -m : 0, stay += kept;
            }
        }
        if ((q->lines[k] = left)) {
            k++;
            continue;
        }
        if ((*e & 3) == 3)
            *(volatile u64 *)e &= ~TD_BITS;
        if (k == --q->n)
            break;
        q->lines[k] = q->lines[q->n], q->va[k] = q->va[q->n], q->at[k] = q->at[q->n];
        e = TAB(q->at[k]);
        if ((*e & 3) == 3)
            *(volatile u64 *)e = (*e & ~TD_BITS) | TD_NUM(k);
    }
    c->nrec += lines * 8;
    if (stay > NLINES && q != REGS(SLOTS)) // the upper half would take every address space with it
        q->full = 1;
}
#undef ON
/* Forgets the dead records. */
S_FN void rec_pack(Recs *q) {
    u32 n = 0;
    for (u64 *p = (u64 *)q->ix, *e = p + sizeof q->ix / 8; p < e; p += 8)
        p[0] = p[1] = p[2] = p[3] = p[4] = p[5] = p[6] = p[7] = 0;
    for (u32 k = 0; k < q->n; k++)
        if (!(q->r[k].key & REC_DEAD)) {
            u32 at;
            Rec r = q->r[k];
            rec_find(q, r.key & ~4095ull, &at);
            q->r[n++] = r;
            q->ix[at] = n;
        }
    q->n = n;
}
/* Drops the translations of pages with code whose entries in the guest's tables changed. 1: there were some. */
S_FN int rec_check(CPU *c, Recs *q) {
    int code = q->stale;
    u32 dead = 0;
    q->stale = 0;
    c->nwalk = c->nwalk + 1 & 0xffff;
    if (!c->nwalk) { // the numbers start again
        for (u32 k = 0; k < 64; k++)
            *(volatile u64 *)&c->walks[k].top = 0;
        c->nwalk = 1;
    }
    u64 root = c->cr3 & PTE_PA, gen = c->nwalk << 48;
    c->nrec += q->n;
    for (u32 k = 0; k < q->n; k++) {
        Rec *r = &q->r[k];
        if (r->key & REC_DEAD) {
            dead++;
            continue;
        }
        u64 va = r->key & ~4095ull, top = (va << 16 >> 37) | gen;
        __typeof__(c->walks[0]) *w = &c->walks[(top ^ top >> 6) & 63];
        if (w->top != top) { // down to the table with the page's entry; 0: something else is there
            u64 t = root, e = 0;
            u32 perm = 3;
            int l;
            w->top = top, w->tab = w->big = 0;
            for (l = 3; l; l--) {
                if (!is_mem(c, t) || !((e = ((u64 *)RAM(t))[va >> (12 + 9 * l) & 511]) & PTE_P))
                    break;
                perm &= (e >> 1 & 3) | 4, perm |= e >> 63 << 2;
                t = e & PTE_PA;
                if (l < 3 && e & PTE_PS) {
                    w->big = e, perm |= l << 3;
                    break;
                }
            }
            if (!l && is_mem(c, t))
                w->tab = t;
            w->perm = perm;
            c->nwalked++;
        }
        u64 tab = w->tab;
        u32 perm = w->perm;
        u64 e = w->big;
        u32 p = perm;
        if (tab) {
            e = ((u64 *)RAM(tab))[va >> 12 & 511];
            p = (p & ((e >> 1 & 3) | 4)) | e >> 63 << 2;
        }
        if (e != r->pte || p != (r->key & 31)) { // an accessed or dirty bit alone leaves the code as it was
            drop_page(c, va);
            if (r->key & REC_CODE && !((e ^ r->pte) & ~(u64)(PTE_A | PTE_D)) && p == (r->key & 31)) {
                r->pte = e; // still a page with code, which INVLPG has to know
                continue;
            }
            code |= r->key & REC_CODE;
            r->key = va | REC_DEAD;
        }
    }
    if (dead > 128 && dead * 2 > q->n)
        rec_pack(q);
    return code;
}
/* A CR3 write. -1: the host has to start the mirror again. 1: upper-half code that is not global may have moved. */
S_FN int space_switch(CPU *c, u64 v) {
    int pc = c->cr4 >> 17 & 1, pcid = pc ? v & 0xfff : 0, noflush = pc && v >> 63, s, lru = 0;
    if (RECS(SLOTS)->full || REGS(SLOTS)->full || c->next_asid >= c->asids - 2)
        return -1;
    c->cr3 = v & ~(1ull << 63);
    int local = rec_check(c, RECS(SLOTS));
    reg_check(c, REGS(SLOTS));
    for (s = 0; s < SLOTS && (c->slots[s].pcid != pcid || (!pc && c->slots[s].cr3 != c->cr3)); s++)
        if (c->slots[s].pcid < 0 || (c->slots[lru].pcid >= 0 && c->slots[s].used < c->slots[lru].used))
            lru = s;
    int known = s < SLOTS && (noflush || (c->slots[s].cr3 == c->cr3 && !RECS(s)->full && !REGS(s)->full));
    if (s == SLOTS)
        s = lru;
    if (!known) {
        drop(c, TAB(c->slots[s].root), 3, 256);
        rec_clear(RECS(s)), REGS(s)->n = REGS(s)->full = 0;
        c->slots[s].pcid = pcid;
        fresh_asid(c, s);
    } else if (!noflush) {
        c->root[0] = c->slots[s].root;
        reg_check(c, REGS(s));
        if (rec_check(c, RECS(s)))
            fresh_asid(c, s);
    }
    c->slots[s].cr3 = c->cr3;
    activate(c, s);
    return local;
}
