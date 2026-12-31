// SPDX-License-Identifier: GPL-3.0-only
// Translated blocks that all cores share. The engines lie at the same address in every core's VM, so a block is the same
// wherever it was made but for its branches to the runtime and its links' numbers: a core that needs one takes a copy,
// and with it the ones that its page's code goes on to. A copy is good while the guest's bytes are the ones it was made
// from; they are compared after the page is protected. Included by jit.c.
typedef struct {
    u64 va, pa0, pa1;
    u32 next, ncode, nlink, nmap, nrel;
    u16 lo, hi; // bytes of the first page that it depends on; from a second page: n1
    u8 cpl, mode, env, n1;
} Tmpl; // followed by the code, the links, the maps, the relocations and the bytes
typedef struct {
    u64 target;
    u32 slot; // offset in the code
    u8 far_, kern;
} TLink;
enum { STORE = 1 << 30, SHASH = 1 << 20 };
static struct {
    u8 *mem;
    u32 *hash;
    u32 used, on;
} half[2]; // one is filled; when it is full the other one is emptied and takes its place
static int store_cur, store_full, reading[MAXCPU];
static pthread_mutex_t store_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local u64 st_got, st_put, st_differ, st_turn;

static void store_init(void) {
    for (int k = 0; k < 2; k++) {
        half[k].mem = mmap(0, STORE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        half[k].hash = calloc(SHASH, 4);
        half[k].used = 8, half[k].on = 1;
    }
}
static void store_turn(void) {
    jit_out(); // a core that reads may wait for one that writes to RAM, and that one for this core
    pthread_mutex_lock(&store_mu);
    if (store_full) {
        int o = !store_cur;
        ST(half[o].on, 0);
        for (int k = 0; k < ncpu; k++)
            while (LD(reading[k]))
                sched_yield();
        memset(half[o].hash, 0, SHASH * 4);
        half[o].used = 8;
        ST(half[o].on, 1);
        ST(store_cur, o);
        ST(store_full, 0);
        st_turn++;
    }
    pthread_mutex_unlock(&store_mu);
    jit_in();
}
static void chain(u32 *head, u32 *next, u32 at) {
    u32 was = __atomic_load_n(head, __ATOMIC_ACQUIRE);
    do
        *next = was;
    while (!__atomic_compare_exchange_n(head, &was, at, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}
/* The block at the end of the code, before anything is linked. */
static void store_put(Block *b, u32 first_link) {
    u32 nl = nlinks - first_link, n0 = b->hi - b->lo, n1 = b->pa1 != ~0ull ? 15 : 0;
    u32 size = sizeof(Tmpl) + b->ncode * 4 + nl * sizeof(TLink) + b->nmap * sizeof(Map) + nrel * sizeof *rel + n0 + n1;
    size = (size + 15) & ~7u;
    ST(reading[cpu->id], 1);
    int h = LD(store_cur);
    u32 at;
    if (LD(store_full) || (at = __atomic_fetch_add(&half[h].used, size, __ATOMIC_SEQ_CST)) + size > STORE) {
        ST(store_full, 1);
        ST(reading[cpu->id], 0);
        return;
    }
    Tmpl *t = (Tmpl *)(half[h].mem + at);
    *t = (Tmpl){b->va, b->pa0, b->pa1, 0, b->ncode, nl, b->nmap, nrel, b->lo, b->hi, b->cpl, b->mode, b->env, n1};
    u32 *code = (u32 *)(t + 1);
    memcpy(code, b->code, b->ncode * 4);
    for (u32 k = 0; k < nrel; k++)
        if (rel[k].link == ~0u) { // relative to the local runtime
            u32 *w = code + rel[k].at;
            *w = (*w & 0xfc000000) | ((*w + rt_distance(b->code)) & 0x3ffffff);
        }
    TLink *l = (TLink *)(code + b->ncode);
    for (u32 k = 0; k < nl; k++) {
        Link *m = &links[first_link + k];
        TLink x = {m->target, m->slot - b->code, m->far_, m->kern};
        memcpy((u8 *)l + k * sizeof x, &x, sizeof x);
    }
    u8 *q = (u8 *)l + nl * sizeof *l;
    memcpy(q, maps + b->map, b->nmap * sizeof(Map)), q += b->nmap * sizeof(Map);
    for (u32 k = 0; k < nrel; k++) {
        u32 x[2] = {rel[k].at, rel[k].link == ~0u ? ~0u : rel[k].link - first_link};
        memcpy(q, x, 8), q += 8;
    }
    memcpy(q, cpu->ram + (b->pa0 & ~4095ull) + b->lo, n0);
    if (n1)
        memcpy(q + n0, cpu->ram + (b->pa1 & ~4095ull), n1);
    chain(&half[h].hash[hidx(b->va, b->pa0, b->cpl)], &t->next, at / 8);
    ST(reading[cpu->id], 0);
    st_put++;
}
static Block *store_take(const Tmpl *t) {
    const u32 *code = (const u32 *)(t + 1);
    const u8 *l = (const u8 *)(code + t->ncode), *m = l + t->nlink * sizeof(TLink), *r = m + t->nmap * sizeof(Map);
    u32 first = nlinks;
    Block *b = &blocks[nblocks++];
    *b = (Block){.va = t->va, .pa0 = t->pa0, .pa1 = t->pa1, .code = p, .ncode = t->ncode, .nmap = t->nmap, .map = nmaps, .lo = t->lo, .hi = t->hi, .cpl = t->cpl, .mode = t->mode, .env = t->env};
    memcpy(p, code, t->ncode * 4);
    u32 at = rt_distance(p);
    for (u32 k = 0; k < t->nrel; k++, r += 8) {
        u32 x[2];
        memcpy(x, r, 8);
        u32 *w = p + x[0];
        if (x[1] == ~0u)
            *w = (*w & 0xfc000000) | ((*w - at) & 0x3ffffff);
        else
            link_id(w, first + x[1]);
    }
    for (u32 k = 0; k < t->nlink; k++) {
        TLink x;
        memcpy(&x, l + k * sizeof x, sizeof x);
        links[nlinks++] = (Link){.target = x.target, .slot = p + x.slot, .far_ = x.far_, .kern = x.kern};
    }
    memcpy(maps + nmaps, m, t->nmap * sizeof(Map));
    nmaps += t->nmap;
    p += t->ncode;
    finish(b, first);
    st_got++;
    return b;
}
static int store_same(const Tmpl *t) {
    const u8 *q = (const u8 *)(t + 1) + t->ncode * 4 + t->nlink * sizeof(TLink) + t->nmap * sizeof(Map) + t->nrel * 8;
    u32 n0 = t->hi - t->lo;
    if (!memcmp(q, cpu->ram + (t->pa0 & ~4095ull) + t->lo, n0) && (!t->n1 || !memcmp(q + n0, cpu->ram + (t->pa1 & ~4095ull), t->n1)))
        return 1;
    st_differ++;
    return 0;
}
/* A copy of the block, if some core has made it from the bytes that are there now. */
static Block *store_get(u64 va, u64 pa0, u64 pa1) {
    if (!block_room() || heat[pa0 >> hv_gs] >= HOT || (pa1 != ~0ull && heat[pa1 >> hv_gs] >= HOT))
        return 0;
    Block *b = 0;
    int env = block_env(cpu), safe = 0, tries = 4, // code that keeps changing leaves many versions
         cur = LD(store_cur);
    u32 hx = hidx(va, pa0, tcpl);
    ST(reading[cpu->id], 1);
    for (int k = 0; k < 2 && !b; k++) {
        int h = cur ^ k;
        if (!LD(half[h].on))
            continue;
        for (u32 at = __atomic_load_n(&half[h].hash[hx], __ATOMIC_ACQUIRE); at && !b;) {
            const Tmpl *t = (const Tmpl *)(half[h].mem + at * 8ull);
            at = t->next;
            if (t->va != va || t->pa0 != pa0 || t->cpl != tcpl || t->mode != tmode || t->env != env || (t->pa1 != ~0ull && t->pa1 != pa1))
                continue;
            if (!safe) { // before the bytes are read
                protect(pa0);
                if (pa1 != ~0ull)
                    protect(pa1);
                safe = 1;
            }
            if (store_same(t))
                b = store_take(t);
            else if (!--tries)
                break;
        }
    }
    ST(reading[cpu->id], 0);
    return b;
}
/* What b goes on to in its page comes too, if it is in the store: that saves leaving the VM for each of them. */
static int pull_max = -1;
static void store_pull(Block *b) {
    u32 n = 0;
    if (pull_max < 0)
        pull_max = getenv("PULL") ? atoi(getenv("PULL")) : 48;
    u64 pg = b->pa0 & ~4095ull;
    for (u32 at = b - blocks; at < nblocks && n < (u32)pull_max; at++) {
        Block *w = &blocks[at];
        for (u32 k = w->link0; k < w->link1 && n < (u32)pull_max; k++) {
            Link *l = &links[k];
            if (l->far_ || l->to)
                continue;
            u64 t = l->target, pa = pg | (t & 4095);
            Block *to = lookup(t, pa, ~0ull);
            if (!to && (to = store_get(t, pa, ~0ull)))
                n++;
            if (to)
                link_to(cpu, l, to);
        }
    }
}
