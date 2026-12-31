// SPDX-License-Identifier: GPL-3.0-only
// Small content-addressed cache of translated blocks, included by jit.c.
// When blocks are killed (SMC, granule kills, EX_STALE) or identical code is mapped into a new physical page
// (copy-on-write, DLL reload, process restart), a matching template can be revived after verifying the exact
// guest bytes [lo, hi) match byte-for-byte.
//
// Concurrency: two fixed-size bump arenas (half[2]). Readers/writers announce themselves in rev_reading[cpu->id].v
// with SEQ_CST before checking half[h].on; rotation clears half[o].on and waits for all rev_reading[].v to clear
// before resetting half[o]. No thread ever blocks or acquires another lock while rev_reading[].v is set.

enum {
    REV_HALF = 8 << 20,      // 8 MiB per half (16 MiB total)
    REV_HASH_BITS = 16,      // 65536 buckets per half (256 KiB each)
    REV_HASH = 1u << REV_HASH_BITS,
    REV_CHAIN_MAX = 8,       // bounded probe depth per half
};

typedef struct {
    u64 hash64;
    u64 va;
    u32 next;                // offset / 8 in half[h].mem, 0 = end
    u32 mode_key;            // off | cpl | mode | env | reloc_en | hot | high
    u32 ncode, nlink, nmap, nrel;
    u16 lo, hi;              // [lo, hi) in page 0 (hi <= 4096)
    u16 ninsn;               // x86 instruction count
    u8 reloc;                // Block.reloc
    u8 pi;                   // 1: position-independent (any page_va with same off), 0: va must match
    u8 pad[2];
} RevTmpl;

typedef struct {
    u64 target;              // page offset if reloc, else original VA
    u32 slot;                // word offset from block start
    u8 far_, kern, reloc, pad;
} RevLink;

typedef struct {
    u32 at;                  // word offset from block start
    u32 link;                // ~0u: runtime branch (b_rt), else relative link index (0..nlink-1)
} RevRel;

static struct {
    u8 *mem;
    u32 *hash;
    u32 used;
    int on;
} rev_half[2];

static int rev_cur, rev_ready;
static struct { int v; } __attribute__((aligned(128))) rev_reading[MAXCPU];
static pthread_mutex_t rev_mu = PTHREAD_MUTEX_INITIALIZER;

static _Thread_local u64 st_kill_blocks;
static _Thread_local u64 st_revive_hit, st_revive_hit_pi, st_revive_miss, st_revive_byte_miss;
static _Thread_local u64 st_revive_bytes, st_revive_put, st_revive_turn;

static inline u64 rev_mix(u64 x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static inline u32 rev_mode_key(CPU *c, u64 va, int hot) {
    int high_bit = (va >> 63) && !tcpl;
    return (u32)(va & 4095)
         | ((u32)(tcpl & 3) << 12)
         | ((u32)(tmode & 15) << 14)
         | ((u32)(block_env(c) & 7) << 18)
         | ((u32)(c->reloc_enabled != 0) << 21)
         | ((u32)(hot != 0) << 22)
         | ((u32)(high_bit != 0) << 23);
}

static inline u64 rev_hash(const u8 *pg, u32 off, u32 mode_key) {
    u32 plen = 4096 - off;
    if (plen > 16)
        plen = 16;
    u64 w0 = 0, w1 = 0;
    if (plen == 16) {
        memcpy(&w0, pg + off, 8);
        memcpy(&w1, pg + off + 8, 8);
    } else {
        u8 tmp[16] = {0};
        memcpy(tmp, pg + off, plen);
        memcpy(&w0, tmp, 8);
        memcpy(&w1, tmp + 8, 8);
    }
    u64 h = rev_mix((u64)mode_key ^ 0x9e3779b97f4a7c15ull);
    h = rev_mix(h ^ w0);
    h = rev_mix(h ^ w1);
    return h;
}

static inline u32 rev_bucket(u64 h) {
    return (u32)(h ^ (h >> 32)) & (REV_HASH - 1);
}

static inline s64 rev_rt_dist(const u32 *code) {
    u64 k = (u64)((const u8 *)code - SH_BASE) / AREA_SIZE;
    u8 *base = SH_BASE + S_RT(k < NAREAS ? k : NAREAS - 1);
    return ((s64)base - (s64)code) / 4;
}

static void revive_init(void) {
    if (rev_ready || jit_no_revive)
        return;
    for (int k = 0; k < 2; k++) {
        void *m = mmap(0, REV_HALF, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        u32 *ht = calloc(REV_HASH, 4);
        if (m == MAP_FAILED || !ht) {
            if (m != MAP_FAILED)
                munmap(m, REV_HALF);
            free(ht);
            for (int j = 0; j < k; j++) {
                munmap(rev_half[j].mem, REV_HALF);
                free(rev_half[j].hash);
                rev_half[j].mem = NULL;
                rev_half[j].hash = NULL;
                rev_half[j].on = 0;
            }
            return;
        }
        rev_half[k].mem = m;
        rev_half[k].hash = ht;
        rev_half[k].used = 8;
        rev_half[k].on = 1;
    }
    rev_cur = 0;
    rev_ready = 1;
}

static void revive_wait_readers(void) {
    for (int k = 0; k < ncpu; k++)
        while (__atomic_load_n(&rev_reading[k].v, __ATOMIC_SEQ_CST))
            __builtin_arm_yield();
}

static void revive_reset(void) {
    if (!rev_ready)
        return;
    pthread_mutex_lock(&rev_mu);
    for (int k = 0; k < 2; k++)
        __atomic_store_n(&rev_half[k].on, 0, __ATOMIC_SEQ_CST);
    revive_wait_readers();
    for (int k = 0; k < 2; k++) {
        memset(rev_half[k].hash, 0, REV_HASH * 4);
        __atomic_store_n(&rev_half[k].used, 8, __ATOMIC_RELAXED);
        __atomic_store_n(&rev_half[k].on, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&rev_cur, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&rev_mu);
}

static void revive_rotate(int full_h) {
    if (pthread_mutex_trylock(&rev_mu) != 0)
        return;
    if (__atomic_load_n(&rev_cur, __ATOMIC_RELAXED) == full_h) {
        int o = !full_h;
        __atomic_store_n(&rev_half[o].on, 0, __ATOMIC_SEQ_CST);
        revive_wait_readers();
        memset(rev_half[o].hash, 0, REV_HASH * 4);
        __atomic_store_n(&rev_half[o].used, 8, __ATOMIC_RELAXED);
        __atomic_store_n(&rev_half[o].on, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&rev_cur, o, __ATOMIC_RELEASE);
        st_revive_turn++;
    }
    pthread_mutex_unlock(&rev_mu);
}

static void rev_chain(u32 *head, u32 *next, u32 at8) {
    u32 was = __atomic_load_n(head, __ATOMIC_ACQUIRE);
    do
        *next = was;
    while (!__atomic_compare_exchange_n(head, &was, at8, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}

/* Save a validated, unpatched, non-crossing block into the revival cache.
 * Caller passes a stable snapshot of page 0 (pg_snap) and the block's relocation list. */
static void revive_put(const Pending *po, const u8 *pg_snap, int hot, int pi,
                       const Reloc *rels, u32 nrel_in) {
    if (jit_no_revive || !rev_ready || nrel_in == ~0u)
        return;
    const Block *b = po->b;
    if (BPA1(b) != ~0ull || b->hi > 4096 || b->lo >= b->hi)
        return;
    u32 nbytes = b->hi - b->lo;
    u32 nl = po->last_link - po->first_link;
    size_t size = sizeof(RevTmpl) + b->ncode * 4ull + nl * sizeof(RevLink) +
                  b->nmap * sizeof(Map) + nrel_in * sizeof(RevRel) + nbytes;
    size = (size + 7ull) & ~7ull;
    if (size > REV_HALF / 16)
        return;

    u32 off = (u32)(b->va & 4095);
    u32 mk = rev_mode_key(cpu, b->va, hot);
    u64 h64 = rev_hash(pg_snap, off, mk);
    u32 bkt = rev_bucket(h64);
    int cid = cpu->id;

    __atomic_store_n(&rev_reading[cid].v, 1, __ATOMIC_SEQ_CST);
    int h = __atomic_load_n(&rev_cur, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&rev_half[h].on, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
        return;
    }

    // Quick dedup check on the head of the current half's bucket.
    u32 at_chk = __atomic_load_n(&rev_half[h].hash[bkt], __ATOMIC_ACQUIRE);
    for (int tries = 0; at_chk && tries < 2; tries++) {
        const RevTmpl *e = (const RevTmpl *)(rev_half[h].mem + at_chk * 8ull);
        at_chk = e->next;
        if (e->hash64 == h64 && e->mode_key == mk && e->lo == b->lo && e->hi == b->hi &&
            e->pi == (u8)pi && (pi || e->va == b->va)) {
            const u8 *eb = (const u8 *)(e + 1) + e->ncode * 4ull + e->nlink * sizeof(RevLink) +
                           e->nmap * sizeof(Map) + e->nrel * sizeof(RevRel);
            if (!memcmp(eb, pg_snap + b->lo, nbytes)) {
                __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
                return;
            }
        }
    }

    // Saturating CAS bump so used never exceeds REV_HALF or wraps.
    u32 at = __atomic_load_n(&rev_half[h].used, __ATOMIC_RELAXED);
    for (;;) {
        if ((size_t)at + size > REV_HALF) {
            __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
            revive_rotate(h);
            return;
        }
        if (__atomic_compare_exchange_n(&rev_half[h].used, &at, at + (u32)size, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            break;
    }

    RevTmpl *t = (RevTmpl *)(rev_half[h].mem + at);
    *t = (RevTmpl){
        .hash64 = h64, .va = b->va, .next = 0, .mode_key = mk,
        .ncode = b->ncode, .nlink = nl, .nmap = b->nmap, .nrel = nrel_in,
        .lo = (u16)b->lo, .hi = (u16)b->hi, .ninsn = (u16)po->n,
        .reloc = b->reloc, .pi = (u8)pi
    };
    u8 *q = (u8 *)(t + 1);
    u32 *code = (u32 *)q;
    memcpy(code, BCODE(b), b->ncode * 4ull);
    s64 rtd = rev_rt_dist(BCODE(b));
    for (u32 k = 0; k < nrel_in; k++) {
        if (rels[k].link == ~0u) {
            u32 *w = code + rels[k].at;
            *w = (*w & 0xfc000000u) | ((*w - (u32)rtd) & 0x3ffffffu);
        }
    }
    q += b->ncode * 4ull;
    for (u32 k = 0; k < nl; k++) {
        const Link *m = &links[po->first_link + k];
        RevLink rl = {
            .target = m->target,
            .slot = (u32)(LSLOT(m) - BCODE(b)),
            .far_ = m->far_, .kern = m->kern, .reloc = m->reloc
        };
        memcpy(q, &rl, sizeof rl);
        q += sizeof rl;
    }
    memcpy(q, maps + b->map, b->nmap * sizeof(Map));
    q += b->nmap * sizeof(Map);
    for (u32 k = 0; k < nrel_in; k++) {
        RevRel rr = {
            .at = rels[k].at,
            .link = rels[k].link == ~0u ? ~0u : rels[k].link - po->first_link
        };
        memcpy(q, &rr, sizeof rr);
        q += sizeof rr;
    }
    memcpy(q, pg_snap + b->lo, nbytes);

    rev_chain(&rev_half[h].hash[bkt], &t->next, at / 8);
    __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
    st_revive_put++;
}

/* Try to revive a block from the cache into the caller's reserved space. Returns 1 on hit, 0 on miss. */
static int revive_try(u64 va, u64 pa0, const u8 *pg, int hot, Pending *po) {
    if (jit_no_revive || !rev_ready)
        return 0;
    u32 off = (u32)(va & 4095);
    u32 mk = rev_mode_key(cpu, va, hot);
    u64 h64 = rev_hash(pg, off, mk);
    u32 bkt = rev_bucket(h64);
    int cid = cpu->id;
    int saw_byte_miss = 0;

    __atomic_store_n(&rev_reading[cid].v, 1, __ATOMIC_SEQ_CST);
    int cur = __atomic_load_n(&rev_cur, __ATOMIC_SEQ_CST);
    for (int pass = 0; pass < 2; pass++) {
        int h = cur ^ pass;
        if (!__atomic_load_n(&rev_half[h].on, __ATOMIC_SEQ_CST))
            continue;
        u32 at = __atomic_load_n(&rev_half[h].hash[bkt], __ATOMIC_ACQUIRE);
        for (int tries = 0; at && tries < REV_CHAIN_MAX; tries++) {
            const RevTmpl *t = (const RevTmpl *)(rev_half[h].mem + at * 8ull);
            at = t->next;
            if (t->hash64 != h64 || t->mode_key != mk)
                continue;
            if (!t->pi && t->va != va)
                continue;
            if ((size_t)(code_end - p) < t->ncode || t_blk >= t_blk_end ||
                (size_t)(t_lnk_end - t_lnk) < t->nlink || (size_t)(t_map_end - t_map) < t->nmap)
                continue;
            const u8 *base = (const u8 *)(t + 1);
            const u8 *lptr = base + t->ncode * 4ull;
            const u8 *mptr = lptr + t->nlink * sizeof(RevLink);
            const u8 *rptr = mptr + t->nmap * sizeof(Map);
            const u8 *bptr = rptr + t->nrel * sizeof(RevRel);
            u32 nbytes = t->hi - t->lo;
            st_revive_bytes += nbytes;
            if (memcmp(bptr, pg + t->lo, nbytes) != 0) {
                saw_byte_miss = 1;
                continue;
            }

            // Byte-for-byte match! Materialize into reserved space.
            u32 idx = t_blk++, ci = t_chunk;
            u32 first_link = t_lnk;
            Block *b = &blocks[idx];
            memset(b, 0, sizeof *b);
            b->va = va;
            b->pa0 = pa0;
            b->pa1p = ~0u;
            b->codew = CODE_W(p);
            b->ncode = t->ncode;
            b->nmap = t->nmap;
            b->map = t_map;
            b->lo = t->lo;
            b->hi = t->hi;
            b->cpl = tcpl;
            b->mode = tmode;
            b->env = block_env(cpu);
            b->reloc = t->reloc;

            memcpy(p, base, t->ncode * 4ull);
            s64 rtd = rev_rt_dist(p);
            for (u32 k = 0; k < t->nrel; k++) {
                RevRel rr;
                memcpy(&rr, rptr + k * sizeof rr, sizeof rr);
                u32 *w = p + rr.at;
                if (rr.link == ~0u)
                    *w = (*w & 0xfc000000u) | ((*w + (u32)rtd) & 0x3ffffffu);
                else
                    write_link_id(w, first_link + rr.link);
            }
            u64 new_page = va & ~4095ull;
            for (u32 k = 0; k < t->nlink; k++) {
                RevLink rl;
                memcpy(&rl, lptr + k * sizeof rl, sizeof rl);
                Link *lk = &links[t_lnk++];
                memset(lk, 0, sizeof *lk);
                lk->reloc = rl.reloc;
                lk->far_ = rl.far_;
                lk->kern = rl.kern;
                lk->slotw = CODE_W(p + rl.slot);
                if (rl.reloc)
                    lk->target = rl.target; // already page offset
                else if (t->pi && !rl.far_)
                    lk->target = new_page | (rl.target & 4095);
                else
                    lk->target = rl.target;
            }
            memcpy(maps + t_map, mptr, t->nmap * sizeof(Map));
            t_map += t->nmap;
            p += t->ncode;

            st_insn += t->ninsn;
            st_blocks[tcpl]++;
            st_bytes[tcpl] += b->ncode * 4ull;
            po->b = b, po->idx = idx, po->first_link = first_link, po->last_link = t_lnk;
            po->ci = ci, po->n = t->ninsn;
            po->va = va, po->pa0 = pa0, po->skip = 0, po->dup = 0;
            po->pi = t->pi, po->revived = 1, po->rel0 = 0, po->nrel = 0;

            int relocated = (t->va != va);
            __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
            st_revive_hit++;
            if (relocated)
                st_revive_hit_pi++;
            return 1;
        }
    }
    __atomic_store_n(&rev_reading[cid].v, 0, __ATOMIC_RELEASE);
    st_revive_miss++;
    if (saw_byte_miss)
        st_revive_byte_miss++;
    return 0;
}
