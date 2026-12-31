// SPDX-License-Identifier: GPL-3.0-only
// The hypervisor host: one VM with the engine and guest RAM in stage 2, one bare EL1 vCPU, and its exits.
#include "cpu.h"
#include "mmu.h"
#include "pc.h"
#include <Hypervisor/Hypervisor.h>
#include <libkern/OSCacheControl.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <os/object.h>
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <time.h>

/* The VM's physical addresses: the guest's RAM from 0, up to RAM_SPAN, and out of its way the engines and the shared cache. A chip
 * that offers fewer than 40 bits gets them in the last 5 GiB of 36, which leaves 59 GiB for the guest. */
static u64 eng_ipa0 = 1ull << 39, sh_ipa = SH_IPA;
#define ENG_IPA_36 (59ull << 30)
#define SH_IPA_36 (60ull << 30)
#define SH_L2 (E_TTB + 6 * 4096)
#define SH_ALIAS_L2 (SH_L2 + SH_GIB * 4096)
_Static_assert((1ull << 39) + MAXCPU * E_SIZE <= SH_IPA && SH_IPA + SH_SIZE <= (1ull << 40) && ENG_IPA_36 + MAXCPU * E_SIZE <= SH_IPA_36 &&
                   SH_IPA_36 + SH_SIZE <= (1ull << 36), "shared IPA range");
#define CK(x)                                                                                                          \
    do {                                                                                                               \
        hv_return_t r_ = (x);                                                                                          \
        if (r_) {                                                                                                      \
            fprintf(stderr, "hv: %s:%d: %s: %x\n", __FILE__, __LINE__, #x, r_);                                            \
            exit(3);                                                                                                   \
        }                                                                                                              \
    } while (0)
extern char vm_cas_access[], vm_store_access[], vm_access_failed[];
extern char vm_start[], vm_link[], vm_far[], vm_enter[], vm_save[], vm_resume[], vm_dead[];
extern char vmrt_lo[] __asm("section$start$__TEXT$__vmrt"), vmrt_hi[] __asm("section$end$__TEXT$__vmrt");
static _Thread_local hv_vcpu_t vcpu;
static _Thread_local hv_vcpu_exit_t *vx;
static _Thread_local int me; // the core of this thread
static hv_vcpu_t vcpus[MAXCPU];
CPU *cpus[MAXCPU];
u8 *sh_mem;
int ncpu = 1;
int jit_tso = 1;
int hv_cpu_limit = 100;
extern int pc_stopping;
#define LIMIT_WINDOW_NS 10000000ull
static _Thread_local u64 limit_start, limit_armed, limit_used;
/* Duty cycle: wake at the end of the budget through the timer thread, then sleep the window's remainder.
 * Budgets are measured in CPU time and rest in wall time, so a late timer wake (background QoS) or host
 * preemption neither lets the thread run past its share nor sleeps away time it did not run. */
void hv_throttle(CPU *c) {
    if (hv_cpu_limit >= 100)
        return;
    u64 budget = LIMIT_WINDOW_NS * hv_cpu_limit / 100, now = host_ns(), used = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    if (!limit_start || (now - limit_start >= LIMIT_WINDOW_NS && used - limit_used < budget))
        limit_start = now, limit_used = used;
    u64 spent = used - limit_used;
    if (spent >= budget) {
        if (c->halted != 2 && !pc_stopping) {
            u64 want = spent * 100 / hv_cpu_limit, wall = now - limit_start;
            if (want > wall) {
                u64 rest = want - wall;
                struct timespec ts = {rest / 1000000000, rest % 1000000000};
                jit_out();
                while (nanosleep(&ts, &ts) && errno == EINTR)
                    ;
                jit_in();
            }
        }
        limit_start = host_ns(), limit_used = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID), now = limit_start, spent = 0;
    }
    u64 due = now + (budget - spent);
    if (limit_armed != due) {
        limit_armed = due;
        pc_limit_due(c->id, due);
    }
}

_Static_assert(offsetof(CPU, hregs) == 0x180 && offsetof(CPU, rip) == 0x200 && offsetof(CPU, pfv) == 0x210 && offsetof(CPU, exit) == 0x220 &&
                   offsetof(CPU, host_pc) == 0x230 && offsetof(CPU, rsp_shadow) == 0x240 && offsetof(CPU, ttbr0) == 0x250 &&
                   offsetof(CPU, ntlbi) == 0x260 && offsetof(CPU, elr) == 0x268 && offsetof(CPU, irq) == 0x280 && offsetof(CPU, stack_va) == 0x298 &&
                   offsetof(CPU, tlbi) == 0x2a0 && offsetof(CPU, sfl) == 0x3a0 && offsetof(CPU, sc_mode) == 0x3ac && offsetof(CPU, kgsbase) == 0x3b0 &&
                   offsetof(CPU, sc_cs) == 0x3c8 && offsetof(CPU, ctxs) == 0x3d0 && offsetof(CPU, seg[1].sel) == 0x3fc &&
                   offsetof(CPU, seg[2].sel) == 0x40c && offsetof(CPU, seg[2].attr) == 0x40e && offsetof(CPU, relink) == 0x440 && offsetof(CPU, df) == 0x284 &&
                   offsetof(CPU, pm_offset) == 0x450 && offsetof(CPU, fsbase) == 0x288 && offsetof(CPU, gsbase) == 0x290,
               "vm.S knows these offsets");

int hv_gs = 14;
static int prof;
static void *prof_thread(void *a);
u64 host_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
static u64 ev(int id) { return EV + ((u64)id << 32); } // each core's engine has addresses of its own, whatever a TLB keeps
static u64 rtva(const char *sym) { // a symbol of the __vmrt section, in the VM
    return SHV + S_RT(0) + (sym - vm_start);
}
u64 hv_rtva(const char *sym) {
    return rtva(sym);
}
#define RAM_SPAN (1ull << 36)
_Static_assert(RAM_SPAN <= 1ull << 40, "Block.pa0 in link.h");
/* Memory that the Mac and the VM both use. macOS counts mmap's twice in a process's footprint (Activity Monitor) once both have
 * touched it; memory from hv_vm_allocate counts once. It is sparse too, and no slower. HV_MMAP=1: mmap's, for comparison. */
static u8 *shared_mem(u64 len) {
    void *m = NULL;
    if (!getenv("HV_MMAP") && hv_vm_allocate(&m, len, HV_ALLOCATE_DEFAULT) == HV_SUCCESS && m)
        return m;
    m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) {
        fprintf(stderr, "hv: mmap: %s\n", strerror(errno));
        exit(1);
    }
    return m;
}
static CPU *core_init(int id, u8 *ram, u64 ramsize);
/* The address bits for the VM. SF_HOST_TEST=ipa acts as if the Mac offered only 36. */
static uint32_t ipa_bits(void) {
    const char *t = getenv("SF_HOST_TEST");
    uint32_t ipa = 0;
    CK(hv_vm_config_get_max_ipa_size(&ipa));
    if (t && !strcmp(t, "ipa"))
        ipa = 36;
    if (ipa < 36) {
        fprintf(stderr, "hv: this Mac offers virtual machines %u address bits, 36 are needed\n", ipa);
        exit(1);
    }
    if (ipa >= 40)
        return 40;
    eng_ipa0 = ENG_IPA_36, sh_ipa = SH_IPA_36;
    return 36;
}
static void below_engine(u64 end) {
    if (end <= eng_ipa0)
        return;
    fprintf(stderr, "hv: the guest's memory must end below %llu GiB on this Mac\n", eng_ipa0 >> 30);
    exit(1);
}
CPU *hv_init(u64 ramsize) {
    uint32_t bits = ipa_bits();
    hv_vm_config_t cfg = hv_vm_config_create();
    CK(hv_vm_config_set_ipa_size(cfg, bits));
    if (__builtin_available(macOS 26, *))
        if (!getenv("GRANULE16") && hv_vm_config_set_ipa_granule(cfg, HV_IPA_GRANULE_4KB) == HV_SUCCESS)
            hv_gs = 12;
    CK(hv_vm_create(cfg));
    os_release(cfg);
    sh_mem = shared_mem(SH_SIZE);
    CK(hv_vm_map(sh_mem, sh_ipa, SH_SIZE, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
    if ((u64)vmrt_lo != (u64)vm_start || (u64)(vmrt_hi - vmrt_lo) > S_RT_SIZE) {
        fprintf(stderr, "hv: the __vmrt section is not laid out as expected\n");
        exit(1);
    }
    for (u64 k = 0; k < NAREAS; k++) {
        memcpy(sh_mem + S_RT(k), vmrt_lo, vmrt_hi - vmrt_lo);
        sys_icache_invalidate(sh_mem + S_RT(k), S_RT_SIZE);
    }
    u8 *ram = shared_mem(RAM_SPAN); // sparse
    below_engine(ramsize);
    CK(hv_vm_map(ram, 0, ramsize, HV_MEMORY_READ | HV_MEMORY_WRITE));
    return core_init(0, ram, ramsize);
}
CPU *hv_cpu(int id) { // sees the first one's memory and devices
    CPU *a = cpus[0], *c = core_init(id, a->ram, a->ramsize);
    c->hi_size = a->hi_size, c->rom_pa = a->rom_pa, c->rom_size = a->rom_size, c->fb_pa = a->fb_pa, c->fb_size = a->fb_size;
    c->mmio_fast = a->mmio_fast, c->mmio = a->mmio, c->io = a->io;
    return c;
}
/* A core has an engine of its own: its state, its translated code and its tables, at the same VA in each. */
static CPU *core_init(int id, u8 *ram, u64 ramsize) {
    u8 *eng = shared_mem(E_SIZE);
    u64 ENG_IPA = eng_ipa0 + (u64)id * E_SIZE;
    CK(hv_vm_map(eng, ENG_IPA, E_SIZE, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
    CPU *c = (CPU *)eng;
    c->id = me = id;
    c->ram = ram;
    c->no_afp = no_afp;
    c->ramsize = ramsize;
    c->memtop = RAM_SPAN;
    c->eng_ipa = ENG_IPA;
    c->sh_host = (u64)sh_mem;
    c->rt_link = vm_link - vm_start, c->rt_far = vm_far - vm_start;
    u64 *l1e = TAB(E_TTB), *l1p = TAB(E_TTB + 4096), *l2 = TAB(E_TTB + 8192), *l3 = TAB(E_TTB + 12288);
    /* The first GiB of the engine by pieces: CPL 3's jump cache runs at EL0. */
    u64 *l2e = TAB(E_TTB + 4 * 4096), *l3e = TAB(E_TTB + 5 * 4096);
    u64 rw = 3ull << 53 | 1 << 10 | 3 << 8, ro = 1 << 10 | 3 << 8 | A_RO | A_EL0;
    l1e[id * 4] = (ENG_IPA + E_TTB + 4 * 4096) | 3;
    l2e[0] = (ENG_IPA + E_TTB + 5 * 4096) | 3;
    for (u64 i = 0; i < 512; i++)
        l3e[i] = (ENG_IPA + i * 4096) | (rw | A_EL0) | 3;
    for (u64 i = 1; i < E_SIZE >> 21; i++)
        l2e[i] = (ENG_IPA + (i << 21)) | (rw | (i == E_JC >> 21 ? A_EL0 : 0)) | 1; // the tables are EL1's alone
    // All cores point at core 0's L2 tables, one per GiB in each view.
    for (u64 t = 0; t < SH_GIB; t++) {
        u64 primary = SH_L2 + t * 4096, alias = SH_ALIAS_L2 + t * 4096;
        if (!id) {
            u64 *s = TAB(primary), *a = TAB(alias);
            for (u64 i = 0; i < 512; i++) {
                u64 off = (t << 30) + (i << 21);
                s[i] = (sh_ipa + off) | (off < S_HASH ? ro : rw) | 1;
                a[i] = (sh_ipa + off) | rw | 1;
            }
        }
        l1e[((SHV - EV) >> 30) + t] = (eng_ipa0 + primary) | 3;
        l1e[((SHV_ALIAS - EV) >> 30) + t] = (eng_ipa0 + alias) | 3;
    }
    l1e[id * 4 + 1] = (ENG_IPA + E_TTB + 8192) | 3;
    l2[0] = (ENG_IPA + E_TTB + 12288) | 3;
    for (int i = 0; i < RS_SIZE / 4096; i++)
        l3[16 + i] = (ENG_IPA + E_RS + i * 4096) | 3ull << 53 | A_EL0 | 1 << 10 | 3 << 8 | 3;
    for (u64 i = 0; i < 512; i++)
        l1p[i] = i << 30 | 3ull << 53 | 1 << 10 | 3 << 8 | 1;
    c->rs_lo = ev(id) + (RSV - EV) + RS_SIZE;
    c->rs_hi = c->rs_lo + RS_SIZE;
    c->stack_va = ev(id) + E_STACK;
    c->jc_va = ev(id) + E_JC;
    c->code_lo = SHV + S_RT(0);
    c->code_hi = SHV + S_CEND(NAREAS - 1);
    c->host = (u64)c;

    CK(hv_vcpu_create(&vcpu, &vx, NULL));
    CK(hv_vcpu_set_trap_debug_exceptions(vcpu, true)); // BRK leaves the VM
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_MAIR_EL1, 0xff)); // normal write-back
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TCR_EL1,
                           16ull | 1 << 8 | 1 << 10 | 3 << 12 | 16ull << 16 | 1 << 24 | 1 << 26 | 3 << 28 | 2ull << 30 | 2ull << 32 | 1ull << 36));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_VBAR_EL1, rtva(vm_start)));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_CPACR_EL1, 3 << 20));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SP_EL1, ev(me)));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SP_EL0, ev(me)));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_CNTKCTL_EL1, 3));
    CK(hv_vcpu_set_reg(vcpu, HV_REG_FPCR, no_afp ? 0 : 6)); // NEP | AH: scalar results keep the upper lanes, and x86's NaN and MIN/MAX rules
    u64 mmfr0;
    CK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ID_AA64MMFR0_EL1, &mmfr0));
    mmu_asids = (mmfr0 >> 4 & 15) == 2 ? 65536 : 256;
    mmu_reset(c);
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TTBR0_EL1, c->ttbr0));
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TTBR1_EL1, c->ttbr1));
    u64 v;
    CK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SCTLR_EL1, &v));
    v &= ~(2ull | 1 << 3 | 1 << 19); // no alignment checks, no WXN
    v |= 1 << 23; // SPAN: exceptions leave PAN alone
    CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SCTLR_EL1, v | 1 | 4 | 1 << 12));
    if (jit_tso)
        CK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_ACTLR_EL1, 2));
    vcpus[id] = vcpu;
    cpus[id] = c;
    if (!id && getenv("PROF")) {
        prof = 1;
        pthread_t t;
        pthread_create(&t, 0, prof_thread, 0);
    }
    return c;
}
void hv_set_mxcsr(u32 m) { // x86 rounding 0 nearest, 1 down, 2 up, 3 zero; ARM 0 nearest, 1 up, 2 down, 3 zero
    static const u8 rm[4] = {0, 2, 1, 3};
    u64 mode = no_afp ? (u64)((m & 0x8040) == 0x8040) << 24 : 6 | (m >> 15 & 1) << 24 | (m >> 6 & 1); // FZ alone also flushes operands
    CK(hv_vcpu_set_reg(vcpu, HV_REG_FPCR, mode | (u64)rm[m >> 13 & 3] << 22));
}
void hv_wp(CPU *c, u64 pa, int on) {
    if (pa - c->rom_pa < c->rom_size)
        return;
    CK(hv_vm_protect(pa >> hv_gs << hv_gs, 1ull << hv_gs, HV_MEMORY_READ | (on ? 0 : HV_MEMORY_WRITE)));
}
void hv_map(CPU *c, u64 pa, u64 size, int kind) {
    if (!kind)
        CK(hv_vm_unmap(pa, size));
    else {
        below_engine(pa + size);
        CK(hv_vm_map(c->ram + pa, pa, size, HV_MEMORY_READ | (kind == 2 ? HV_MEMORY_WRITE : 0)));
    }
}
void hv_kick(void) {
    for (int k = 0; k < ncpu; k++)
        if (cpus[k])
            hv_vcpus_exit(&vcpus[k], 1);
}
/* PROF=1: looks at every core each millisecond: out of the VM (after which exit), asleep, or which program it runs. */
static volatile u8 prof_state[MAXCPU], prof_due[MAXCPU];
static u32 prof_host[MAXCPU][EX_COUNT], prof_sleep[MAXCPU], prof_rt[MAXCPU], prof_vm[MAXCPU];
static struct { char name[16]; u64 page; u32 n, cpl; } prof_t[1 << 16];
static pthread_mutex_t prof_mu = PTHREAD_MUTEX_INITIALIZER;
static u64 reg(int n);
int jit_where_ok(CPU *c, u64 pc, u64 x24, u64 *va);
int mmu_translate(CPU *c, u64 va, int wr, int user, int fetch, u64 *pa);
static u64 peek(CPU *c, u64 va) {
    u64 pa, v = 0;
    if (!mmu_translate(c, va, 0, 0, 0, &pa) && is_mem(c, pa) && (pa & 4095) <= 4088)
        memcpy(&v, c->ram + pa, 8);
    return v;
}
void hv_proc_name(CPU *c, char nm[16]) { // the running process's image name: Windows 10 22H2's offset, then Windows 11 24H2's
    u64 at;
    memset(nm, 0, 16), nm[0] = '?';
    at = peek(c, (c->cpl ? c->kgsbase : c->gsbase) + 0x188);
    if (at >> 63 && (at = peek(c, at + 0xb8)) >> 63)
        for (int k = 0; k < 2; k++) {
            u64 f = at + (k ? 0x338 : 0x5a8), a = peek(c, f), b = peek(c, f + 8);
            char t[16] = {0};
            memcpy(t, &a, 8), memcpy(t + 8, &b, 7);
            int n = 0, m;
            while (t[n] >= ' ' && t[n] < 127)
                n++;
            for (m = n; m < 16 && !t[m]; m++) // a short name is padded with zeros
                ;
            if (n > 2 && m == 16) {
                memcpy(nm, t, 16);
                return;
            }
        }
}
static void prof_hit(CPU *c) { // Windows 10 22H2's offsets
    u64 pc, rip = 0;
    CK(hv_vcpu_get_reg(vcpu, HV_REG_PC, &pc));
    prof_vm[me]++;
    if (translated_pc(pc))
        jit_where_ok(c, pc, reg(24), &rip);
    else if (runtime_pc(pc))
        prof_rt[me]++, rip = (primary_pc(pc) - (SHV + S_RT(0))) << 12;
    char nm[16];
    hv_proc_name(c, nm);
    pthread_mutex_lock(&prof_mu);
    u32 h = (rip >> 12) * 0x9E3779B1u + nm[0] * 77 + nm[3];
    for (int tries = 0; tries < 64; tries++, h++) { // a full table drops samples
        h &= (1 << 16) - 1;
        if (!prof_t[h].n)
            memcpy(prof_t[h].name, nm, 16), prof_t[h].page = rip >> 12, prof_t[h].cpl = c->cpl;
        if (prof_t[h].page == rip >> 12 && !memcmp(prof_t[h].name, nm, 16)) {
            prof_t[h].n++;
            break;
        }
    }
    pthread_mutex_unlock(&prof_mu);
}
static u32 prof_awake[600][MAXCPU + 1]; // by second: samples with so many cores awake
u64 prof_wakes, prof_wake_ns, prof_wake_max;
static void *prof_thread(void *a) {
    u64 t0 = host_ns();
    usleep(atoi(getenv("PROF")) * 1000000);
    for (;;) {
        usleep(1000);
        u64 sec = (host_ns() - t0) / 1000000000;
        int awake = 0;
        for (int k = 0; k < ncpu; k++)
            awake += cpus[k] && !cpus[k]->halted;
        if (sec < 600)
            prof_awake[sec][awake]++;
        for (int k = 0; k < ncpu; k++)
            if (cpus[k]) {
                int s = prof_state[k];
                if (s == 1)
                    prof_due[k] = 1, hv_vcpus_exit(&vcpus[k], 1);
                else if (cpus[k]->halted)
                    prof_sleep[k]++;
                else
                    prof_host[k][cpus[k]->exit & 0xff]++;
            }
    }
    return a;
}
void prof_print(void) {
    if (!prof)
        return;
    for (int k = 0; k < ncpu; k++)
        fprintf(stderr, "prof: PROF core %d: in the VM %u (runtime %u), asleep %u, host after link %u miss %u interp %u irq %u fault %u save %u stale %u io %u ? %u\n", k, prof_vm[k], prof_rt[k], prof_sleep[k],
                prof_host[k][1], prof_host[k][2], prof_host[k][3], prof_host[k][4], prof_host[k][5], prof_host[k][6], prof_host[k][7], prof_host[k][EX_IO], prof_host[k][0]);
    for (int t = 0; t < 600; t++) {
        u32 n = 0;
        for (int k = 0; k <= ncpu; k++)
            n += prof_awake[t][k];
        if (!n)
            continue;
        fprintf(stderr, "prof: PROF second %d, cores awake:", t);
        for (int k = 0; k <= ncpu; k++)
            fprintf(stderr, " %d: %u%%", k, prof_awake[t][k] * 100 / n);
        fprintf(stderr, "\n");
    }
    fprintf(stderr, "prof: PROF %llu wakes, %.1f us each, at most %.1f\n", prof_wakes, prof_wakes ? prof_wake_ns / 1e3 / prof_wakes : 0, prof_wake_max / 1e3);
    for (u32 h = 0; h < 1 << 16; h++)
        if (prof_t[h].n)
            fprintf(stderr, "prof: PROFPC %u %s %u %llx\n", prof_t[h].n, prof_t[h].name, prof_t[h].cpl, prof_t[h].page);
}
static u64 reg(int n) {
    u64 v;
    CK(hv_vcpu_get_reg(vcpu, HV_REG_X0 + n, &v));
    return v;
}
/* Translated code was written or changed, and its cache maintenance is done. A core that is in the VM may still go on with what it has
 * fetched before that, until something synchronizes its context, and an ISB here is for this core alone. Leaving and entering the VM
 * does it, so every other core comes out once. None needs a lock for that, so the caller may hold any. */
static struct { u32 in, outs; } __attribute__((aligned(128))) vm_state[MAXCPU];
u64 st_sync; // how often
void hv_sync_others(void) {
    __atomic_fetch_add(&st_sync, 1, __ATOMIC_RELAXED);
    u32 was[MAXCPU], wait = 0;
    for (int k = 0; k < ncpu; k++)
        if (k != me && cpus[k]) {
            was[k] = __atomic_load_n(&vm_state[k].outs, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&vm_state[k].in, __ATOMIC_SEQ_CST))
                wait |= 1u << k, hv_vcpus_exit(&vcpus[k], 1);
        }
    for (int k = 0; k < ncpu; k++) {
        if (!(wait >> k & 1))
            continue;
        for (u32 n = 1; __atomic_load_n(&vm_state[k].in, __ATOMIC_SEQ_CST) && __atomic_load_n(&vm_state[k].outs, __ATOMIC_SEQ_CST) == was[k]; n++) {
            if (n & 1023)
                __builtin_arm_yield();
            else
                sched_yield();
        }
    }
}
/* Runs from c->host_pc, or resumes after a fault (host_pc 0). On return c->exit is the reason and the guest's registers
 * are in *c; for EX_FAULT and EX_SAVE c->elr is the ARM address. */
// Keep run set across every in-place resume. Return a trapped runtime write's
// IPA so the JIT can unprotect it after consuming the exit's PC or link ID.
u64 hv_enter(CPU *c) {
    u64 pc, saved_pc = 0;
    u64 trapped = ~0ull;
    CK(hv_vcpu_set_reg(vcpu, HV_REG_PC, rtva(c->host_pc ? vm_enter : vm_resume)));
    CK(hv_vcpu_set_reg(vcpu, HV_REG_CPSR, 0x3c5));
    for (;;) {
        prof_state[me] = 1;
        __atomic_store_n(&vm_state[me].in, 1, __ATOMIC_SEQ_CST);
        __builtin_arm_dsb(11); // ISH: hv_sync_others() sees it before this core fetches anything
        CK(hv_vcpu_run(vcpu));
        __atomic_store_n(&vm_state[me].in, 0, __ATOMIC_SEQ_CST);
        __atomic_fetch_add(&vm_state[me].outs, 1, __ATOMIC_SEQ_CST);
        prof_state[me] = 0;
        c->nexits++;
        if (vx->reason != HV_EXIT_REASON_EXCEPTION) {
            if ((c->halted == 2 || pc_stopping) && !saved_pc) { // told to stop, in code that does not look
                c->exit = EX_IRQ;
                return trapped;
            }
            if (prof_due[me])
                prof_due[me] = 0, prof_hit(c);
            continue;
        }
        u64 esr = vx->exception.syndrome, pa = vx->exception.physical_address;
        int ec = esr >> 26 & 63;
        if (ec == 0x3c && !(esr & 0xffff)) {
            if (saved_pc) {
                c->elr = saved_pc;
                c->far = vx->exception.physical_address;
            }
            return trapped;
        }
        CK(hv_vcpu_get_reg(vcpu, HV_REG_PC, &pc));
        if (ec == 0x3c && (esr & 0xffff) == 2) { // a dead block's BRK #2
            u64 va;
            if (jit_where_ok(c, pc, reg(24), &va)) {
                CK(hv_vcpu_set_reg(vcpu, HV_REG_X16, va));
                CK(hv_vcpu_set_reg(vcpu, HV_REG_PC, rtva(vm_dead)));
                continue;
            }
        }
        if (ec == 0x24 && !saved_pc) {
            u64 rt = primary_pc(pc);
            if (rt == rtva(vm_cas_access) || rt == rtva(vm_store_access)) {
                // Unwind through the helper's normal failure path. In particular,
                // sync already saved the faulting registers before switching stacks.
                trapped = pa;
                CK(hv_vcpu_set_reg(vcpu, HV_REG_PC, rtva(vm_access_failed)));
                continue;
            }
            if (translated_pc(pc) && !is_mem(c, pa) && c->mmio) {
                c->nmmio++;
                // Only handlers that keep core.run set may resume translated code.
                if ((esr >> 24 & 1) && c->mmio_fast) {
                    int n = 1 << (esr >> 22 & 3), wr = esr >> 6 & 1, rt = esr >> 16 & 31;
                    u64 v = wr && rt != 31 ? reg(rt) : 0;
                    if (c->mmio_fast(c, pa, &v, n, wr)) {
                        if (!wr && rt != 31) {
                            int sh = 64 - n * 8;
                            v = esr >> 21 & 1 ? (s64)(v << sh) >> sh : (v << sh) >> sh;
                            if (!(esr >> 15 & 1))
                                v = (u32)v;
                            CK(hv_vcpu_set_reg(vcpu, HV_REG_X0 + rt, v));
                        }
                        CK(hv_vcpu_set_reg(vcpu, HV_REG_PC, pc + 4));
                        c->nmmio_fast++;
                        continue;
                    }
                }
            }
            // Recover the guest instruction before device I/O or code invalidation.
            saved_pc = pc;
            CK(hv_vcpu_set_reg(vcpu, HV_REG_PC, rtva(vm_save)));
            continue;
        }
        u64 e1, e2, e3;
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ESR_EL1, &e1);
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, &e2);
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_FAR_EL1, &e3);
        fprintf(stderr, "hv: unexpected exit: ec %x esr %llx pc %llx ipa %llx va %llx; ESR_EL1 %llx ELR_EL1 %llx FAR_EL1 %llx; rip %llx\n", ec, esr, pc, pa,
                vx->exception.virtual_address, e1, e2, e3, c->rip);
        exit(3);
    }
}
