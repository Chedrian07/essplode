// SPDX-License-Identifier: GPL-3.0-only
// Included by the check_jit build of jit.c only. Use a fresh, single-core cache.
int jit_bench_evict(void) {
    int scatter = getenv("BENCH_SCATTER") != NULL, kernel = getenv("BENCH_KERNEL") != NULL;
    const u32 n = AREA_BLOCKS, stride = getenv("BENCH_DENSE") ? 75 : 512, cross = n / stride;
    u32 *code = (u32 *)(SH_BASE + S_CODE(0)), *other = (u32 *)(SH_BASE + S_CODE(1));
    int sample = getenv("BENCH_SAMPLE_KERNEL") != NULL;
    u32 kept = 0;
    int spaced = getenv("BENCH_SPACED") != NULL;
    size_t words = (S_CEND(0) - S_CODE(0)) / 4;
    if (area_end[0] != code + words || nblocks)
        return 2;
    memset(code, 0, words * 4);
    for (u32 i = 0; i < n + cross; i++) {
        u64 pa = i * 32ull;
        u32 h = block_hash(pa, pa, 3, 0), page = pa >> 12;
        blocks[i] = (Block){.va = pa, .pa0 = pa, .pa1p = ~0u, .cpl = 3,
            .codew = CODE_W(i < n ? code + words * i / n : other + (spaced ? words * (i - n) / cross : (i - n) * 4)),
            .pnext = pages[page]};
        pages[page] = i + 1;
        publish_hash(i, h);
        record_block(i, i < n ? 2 : 1);
        nblocks++;
    }
    for (u32 i = 0; i < n + cross; i++) {
        Block *b = &blocks[i];
        u32 first = i < n ? 2 * i : AREA_LINKS + i - n;
        for (u32 j = first; j < first + (i < n ? 2 : 1); j++) {
            u32 dst = i >= n ? (i - n + 1) * stride - 1 :
                      j % 2 == 0 ? i ^ 1 : i % stride == stride - 1 ? n + i / stride : i ^ 17;
            if (scatter && dst < n && i < n)
                dst = (dst * 65537ull + 12345) % n;
            u32 *slot = BCODE(b) + (j & 1);
            *slot = 0x94000000;
            int far = kernel || (sample && j % 57 == 0);
            kept += far && i >= n;
            links[j] = (Link){.slotw = CODE_W(slot), .orig = *slot, .target = blocks[dst].va, .kern = far, .far_ = far};
            if (!link_to(cpu, &links[j], &blocks[dst]))
                return 3;
        }
    }
    // Populate the other areas with metadata for the same guest addresses,
    // in a different order. This forces eviction through surviving chains.
    u32 limit = getenv("BENCH_FULL") ? MAXBLOCKS : n + cross;
    for (u32 i = n + cross; i < limit; i++) {
        u64 pa = (i * 65537ull % n) * 32;
        u32 page = pa >> 12;
        blocks[i] = (Block){.va = pa, .pa0 = pa, .pa1p = ~0u, .cpl = 3, .pnext = pages[page]};
        pages[page] = i + 1;
        publish_hash(i, block_hash(pa, pa, 3, 0));
        record_block(i, 0);
        nblocks++;
    }
    sh_lock();
    evict_area_locked(0);
    sh_unlock();
    u32 nh = 0, np = 0;
    for (u32 h = 0; h < HASH; h++)
        for (u32 j = hash[h]; j; j = blocks[j - 1].hnext)
            if (j <= n || j > limit || ++nh > limit - n || block_hash(blocks[j - 1].va, blocks[j - 1].pa0, 3, 0) != h)
                return 7;
    for (u32 p = 0; p <= (n + cross - 1) / 128; p++)
        for (u32 j = pages[p]; j; j = blocks[j - 1].pnext)
            if (j <= n || j > limit || ++np > limit - n || blocks[j - 1].pa0 >> 12 != p)
                return 8;
    if (nh != limit - n || np != nh)
        return 9;
    u32 survivors = 0;
    for (u32 h = 0; h < 4096; h++)
        for (u32 j = klinks[h]; j && j != ~0u; j = links[j - 1].knext)
            if (j <= AREA_LINKS || j > AREA_LINKS + cross || ++survivors > cross || vhash(links[j - 1].target) != h)
                return 5;
    if (survivors != kept)
        return 6;
    for (u32 i = 0; i < cross; i++) {
        Link *l = &links[AREA_LINKS + i];
        if (blocks[n + i].in || l->to || *LSLOT(l) != l->orig)
            return 4;
    }
    return 0;
}

#include "../src/pc.h"
static void *evict_peer(void *arg) {
    jit_init(hv_cpu(1));
    sh_lock();
    if (!published[0] || LD(core[0].run))
        abort();
    evict_area_locked(0);
    sh_unlock();
    return NULL;
}
static int device_reads;
static int evict_fast(CPU *c, u64 pa, u64 *v, int n, int wr) {
    if (!LD(core[0].run))
        abort();
    return pa == 0xfee00030 && pc_mmio_fast(c, pa, v, n, wr);
}
static int evict_mmio(CPU *c, u64 pa, void *buf, int n, int wr) {
    if (pa != 0xfee00000 || wr || n != 4 || c->exit != EX_SAVE || ++device_reads != 1)
        abort();
    pc_lock();
    pthread_t peer;
    if (pthread_create(&peer, NULL, evict_peer, NULL) || pthread_join(peer, NULL))
        abort();
    pc_unlock();
    memcpy(buf, &(u32){41}, 4);
    return 1;
}
int jit_check_evict(CPU *c, u64 va, u64 data) {
    // mov eax,[rdi]; mov ecx,[rsi+30h]; mov ebx,[rsi]; inc ebx; hlt
    const u8 code[] = {0x8b, 7, 0x8b, 0x4e, 0x30, 0x8b, 0x1e, 0xff, 0xc3, 0xf4};
    memcpy(c->ram + 0x400000, code, sizeof code);
    *(u32 *)(c->ram + 0x205000) = 17;
    ((u64 *)c->ram)[1537] = 0xfee00003;
    protect(0x3000); // the first load must fall back to set A in the guest PTE
    c->rip = va;
    c->r[RDI] = data;
    c->r[RSI] = data + 4096;
    c->mmio = evict_mmio;
    c->mmio_fast = evict_fast;
    ncpu = 2;
    jit_run(c);
    if (c->nmmio_fast != 1 || c->nmmio != 2 || c->r[RCX] != 0x50014)
        return 1;
    if (!c->irq || LD(gmask[0x3000 >> hv_gs]) || device_reads != 1 || c->r[RAX] != 17 || c->r[RBX] != 41)
        return 1;
    c->irq = 0;
    jit_run(c);
    return c->halted != 1 || c->r[RBX] != 42 || c->rip != va + sizeof code;
}

void jit_revive_counts(u64 out[6]) {
    out[0] = st_kill_blocks;
    out[1] = st_revive_hit;
    out[2] = st_revive_hit_pi;
    out[3] = st_revive_miss;
    out[4] = st_revive_byte_miss;
    out[5] = st_revive_bytes;
}

// A page written and protected again and again keeps one place in the core's list.
int jit_check_protect(void) {
    u32 was = nwp;
    for (int k = 0; k < 100000; k++)
        protect(0x700000), unprotect(0x700000ull >> hv_gs);
    if (nwp - was <= 1)
        return 0;
    printf("protect: %u entries for one page\n", nwp - was);
    return 1;
}

u32 jit_block_hash(u64 va, u64 pa, int cpl, int reloc) {
    return block_hash(va, pa, cpl, reloc);
}
