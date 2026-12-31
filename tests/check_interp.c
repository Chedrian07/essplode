// SPDX-License-Identifier: GPL-3.0-only
// The interpreter against Rosetta 2, one random instruction at a time.
#include "gen.h"
#include "edge.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
int ncpu = 1;
int pc_hyperv;
int pc_hv_msr(CPU *c, u32 m, u64 *v, int write) { return 0; }
void pc_tscdeadline(CPU *c, u64 v) { (void)c, (void)v; }
u64 pc_tscdeadline_rd(CPU *c) { (void)c; return 0; }
u64 host_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
enum { RAM = 32 << 20, B = 2048 };
#define EB 512
static FILE *edge_fi, *edge_fo;
static CPU *edge_cpu;
static State edge_st[EB];
static u8 edge_code[EB][16];
static u32 edge_len[EB];
static u32 edge_mask[EB];
static char edge_name[EB][32];
static int edge_bn, edge_bad, edge_total;
static u8 edge_init[DATA_SZ];
static void edge_flush(void) {
    if (!edge_bn)
        return;
    u32 n = edge_bn;
    fwrite(&n, 4, 1, edge_fi);
    for (int k = 0; k < edge_bn; k++) {
        fwrite(&edge_st[k], sizeof(State), 1, edge_fi);
        fwrite(&edge_len[k], 4, 1, edge_fi);
        fwrite(edge_code[k], 16, 1, edge_fi);
    }
    fwrite(edge_init, DATA_SZ, 1, edge_fi);
    fflush(edge_fi);
    CPU *c = edge_cpu;
    u8 *data = c->ram + 0x200000, *code = c->ram + 0x400000;
    for (int k = 0; k < edge_bn; k++) {
        State want, got;
        u64 hw, h = 0;
        if (fread(&want, sizeof want, 1, edge_fo) != 1 || fread(&hw, 8, 1, edge_fo) != 1) {
            printf("edge oracle died at case %d (%s)\n", edge_total, edge_name[k]);
            exit(1);
        }
        if (!edge_total)
            cpu_reset(c), c->cr0 |= CR0_PG;
        memcpy(data, edge_init, DATA_SZ);
        memcpy(code, edge_code[k], 16);
        memcpy(c->r, edge_st[k].r, 128), memcpy(c->x, edge_st[k].x, 256);
        for (int j = 0; j < 8; j++) c->st[j].m = edge_st[k].mm[j];
        set_rflags(c, edge_st[k].fl);
        c->rip = CODE_VA;
        c->nexc = 0;
        interp_step(c);
        for (int j = 0; j < DATA_SZ / 8; j++)
            h = (h ^ ((u64 *)data)[j]) * 0x100000001b3ull + (h >> 29);
        memcpy(got.r, c->r, 128), memcpy(got.x, c->x, 256), got.fl = get_rflags(c);
        for (int j = 0; j < 8; j++) got.mm[j] = c->st[j].m;
        edge_total++;
        if (c->nexc || memcmp(got.mm, want.mm, 64) || memcmp(got.r, want.r, 128) || memcmp(got.x, want.x, 256) ||
            ((got.fl ^ want.fl) & edge_mask[k]) || h != hw) {
            if (edge_bad++ < 25) {
                printf("MISMATCH edge %s:", edge_name[k]);
                for (int j = 0; j < (int)edge_len[k]; j++) printf(" %02x", edge_code[k][j]);
                printf("%s%s\n", c->nexc ? " [exception]" : "", h != hw ? " [memory]" : "");
                for (int j = 0; j < 16; j++)
                    if (got.r[j] != want.r[j])
                        printf("  r%d: in %llx got %llx want %llx\n", j, (unsigned long long)edge_st[k].r[j],
                               (unsigned long long)got.r[j], (unsigned long long)want.r[j]);
                if ((got.fl ^ want.fl) & edge_mask[k])
                    printf("  flags in %llx got %llx want %llx mask %x\n", (unsigned long long)edge_st[k].fl,
                           (unsigned long long)(got.fl & STATUS), (unsigned long long)(want.fl & STATUS), edge_mask[k]);
            }
        }
    }
    edge_bn = 0;
}
static void edge_hook(const char *nm, int osz, int cnt, const u8 *code, int len, const u64 *r, u64 fl, u32 flmask) {
    static int have_img;
    static u8 img[4096];
    if (!have_img || memcmp(img, ed_pat, 4096)) {
        edge_flush();
        memcpy(img, ed_pat, 4096);
        memset(edge_init, 0, sizeof edge_init);
        memcpy(edge_init + 0x4000, ed_pat, 4096);
        have_img = 1;
    }
    if (edge_bn == EB)
        edge_flush();
    State *st = &edge_st[edge_bn];
    memset(st, 0, sizeof *st);
    memcpy(st->r, r, 128);
    st->fl = fl;
    memcpy(edge_code[edge_bn], code, len);
    edge_len[edge_bn] = len;
    edge_mask[edge_bn] = flmask;
    snprintf(edge_name[edge_bn], sizeof edge_name[0], "%s w%d c%d", nm, osz, cnt);
    edge_bn++;
}
static int check_edges(CPU *c, FILE *fi, FILE *fo, u64 *total) {
    edge_fi = fi, edge_fo = fo, edge_cpu = c;
    edge_bn = edge_bad = edge_total = 0;
    ed_hook = edge_hook;
    edge_all();
    edge_flush();
    ed_hook = 0;
    *total += edge_total;
    printf("interpreter instruction edges: %d cases, %d mismatches\n", edge_total, edge_bad);
    return edge_bad;
}
int main(int argc, char **argv) {
    int rounds = argc > 2 ? atoi(argv[2]) : 50, in[2], out[2], bad = 0;
    if (argc > 3)
        rng_s ^= strtoull(argv[3], 0, 0) * 0x9E3779B97F4A7C15ull;
    pipe(in), pipe(out);
    if (!fork()) {
        dup2(in[0], 0), dup2(out[1], 1), close(in[1]), close(out[0]);
        execl(argv[1], argv[1], NULL);
        _exit(1);
    }
    close(in[0]), close(out[1]);
    FILE *fi = fdopen(in[1], "w"), *fo = fdopen(out[0], "r");
    CPU *c = mmap(0, 192 << 20, 3, MAP_ANON | MAP_PRIVATE, -1, 0); // the engine's layout, without a VM
    c->ram = mmap(0, RAM, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    c->ramsize = RAM;
    c->eng_ipa = 1ull << 39;
    u64 *pt = (u64 *)c->ram; // PML4 at 0, PDPT 1000, PD 2000 (data), PD 3000 (code)
    pt[0] = 0x1003;
    pt[512 + 8] = 0x2003;
    for (int k = 0; k < 512; k++)
        pt[1024 + k] = 0;
    pt[1024] = 0x200083;       // DATA_VA
    pt[1024 + 128] = 0x400083; // CODE_VA
    u8 *data = c->ram + 0x200000, *code = c->ram + 0x400000;
    static u8 init[DATA_SZ];
    static State st[B];
    static Insn ins[B];
    static u8 cb[B][16];
    u64 total = 0, per[64] = {0};
    for (int r = 0; r < rounds; r++) {
        for (int k = 0; k < DATA_SZ / 16; k++)
            rxmm((Xmm *)init + k);
        u32 n = B;
        fwrite(&n, 4, 1, fi);
        for (int k = 0; k < B; k++) {
            rstate(&st[k]);
            u8 b[32] = {0};
            u32 l = gen_insn(b, &ins[k], 0);
            memcpy(cb[k], b, 16);
            fwrite(&st[k], sizeof(State), 1, fi), fwrite(&l, 4, 1, fi), fwrite(b, 16, 1, fi);
        }
        fwrite(init, DATA_SZ, 1, fi), fflush(fi);
        for (int k = 0; k < B; k++) {
            State want, got;
            u64 hw, h = 0;
            if (!fread(&want, sizeof want, 1, fo) || !fread(&hw, 8, 1, fo)) {
                printf("the oracle died at case %d: op %x\n", k, ins[k].opc);
                for (int j = 0; j < ins[k].len; j++) printf("%02x ", cb[k][j]);
                return 1;
            }
            if (!r && !k)
                cpu_reset(c), c->cr0 |= CR0_PG;
            memcpy(data, init, DATA_SZ);
            memcpy(code, cb[k], 16);
            memcpy(c->r, st[k].r, 128), memcpy(c->x, st[k].x, 256);
            for (int j = 0; j < 8; j++) c->st[j].m = st[k].mm[j];
            set_rflags(c, st[k].fl);
            c->rip = CODE_VA;
            c->nexc = 0;
            interp_step(c);
            for (int j = 0; j < DATA_SZ / 8; j++)
                h = (h ^ ((u64 *)data)[j]) * 0x100000001b3ull + (h >> 29);
            memcpy(got.r, c->r, 128), memcpy(got.x, c->x, 256), got.fl = get_rflags(c);
            for (int j = 0; j < 8; j++) got.mm[j] = c->st[j].m;
            u32 mask = STATUS & ~undefined(&ins[k], st[k].r[1]);
            if (ins[k].op == O_CMPXCHG)
                mask = ZF; // Rosetta subtracts the other way round; the manual says accumulator - destination
            if (ins[k].op == O_CMPXCHG && ins[k].osz == 4 && (u32)want.r[0] == (u32)got.r[0])
                want.r[0] = got.r[0]; // Rosetta zero-extends EAX after a match as well
            int rcp = ins[k].op == O_SSE && ((ins[k].opc & 0xff) == 0x52 || (ins[k].opc & 0xff) == 0x53);
            total++;
            per[ins[k].op]++;
            if (c->nexc || memcmp(got.mm, want.mm, 64) || memcmp(got.r, want.r, 128) || (memcmp(got.x, want.x, 256) && !rcp) || (got.fl ^ want.fl) & mask || (h != hw && ins[k].op != O_PUSHF)) {
                if (bad++ < 25) {
                    printf("MISMATCH op %d opc %x osz %d:", ins[k].op, ins[k].opc, ins[k].osz);
                    for (int j = 0; j < ins[k].len; j++) printf(" %02x", cb[k][j]);
                    printf("%s%s\n", c->nexc ? " [exception]" : "", h != hw ? " [memory]" : "");
                    for (int j = 0; j < 8; j++)
                        if (got.mm[j] != want.mm[j]) printf("  mm%d: %llx vs %llx\n", j, got.mm[j], want.mm[j]);
                    for (int j = 0; j < 16; j++) {
                        if (got.r[j] != want.r[j]) printf("  r%d: in %llx got %llx want %llx\n", j, st[k].r[j], got.r[j], want.r[j]);
                        if (memcmp(&got.x[j], &want.x[j], 16)) printf("  x%d: in %llx:%llx got %llx:%llx want %llx:%llx\n", j, st[k].x[j].q[1], st[k].x[j].q[0], got.x[j].q[1], got.x[j].q[0], want.x[j].q[1], want.x[j].q[0]);
                    }
                    if ((got.fl ^ want.fl) & mask) printf("  flags in %llx got %llx want %llx (mask %x) rcx %llx\n", st[k].fl, got.fl & STATUS, want.fl & STATUS, mask, st[k].r[1]);
                }
            }
        }
    }
    bad += check_edges(c, fi, fo, &total);
    printf("interpreter against Rosetta: %llu instructions, %d mismatches\n", total, bad);
    return bad != 0;
}
