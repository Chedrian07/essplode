// SPDX-License-Identifier: GPL-3.0-only
// Several cores: start-up, memory order, locked operations, interrupts between cores, code changed by another core, and
// page table changes. Run with superfast -p N.
#include "guest.h"
#define AP ((volatile u32 *)0xfee00000)
#define N 8
#define ALIGN __attribute__((aligned(4096)))
static volatile u32 up, go, done, phase, bad;
__attribute__((used)) volatile u32 ipis[N];
__attribute__((used)) u8 stacks[N][16384] ALIGN;
static u64 pd[512] ALIGN, idt[512] ALIGN;
static volatile int ncpu = 1;
static int id(void) { return AP[8] >> 24; }
static void pause_(void) { __asm__ volatile("pause"); }
static void serialize(void) { u32 a = 0; __asm__ volatile("cpuid" : "+a"(a) :: "rbx", "rcx", "rdx", "memory"); }

__asm__(".globl _tramp, _tramp_end\n.code16\n_tramp: cli\n movw %cs, %ax\n movw %ax, %ds\n lgdtl 0x100\n movl $0x620, %eax\n movl %eax, %cr4\n"
        "movl $0x1000, %eax\n movl %eax, %cr3\n movl $0xc0000080, %ecx\n movl $0xd01, %eax\n xorl %edx, %edx\n wrmsr\n"
        "movl $0x80010033, %eax\n movl %eax, %cr0\n ljmpl *0x110\n_tramp_end:\n.code64\n"
        ".globl _entry64\n_entry64: movw $16, %ax\n movw %ax, %ds\n movw %ax, %es\n movw %ax, %ss\n"
        "movl $0xfee00020, %eax\n movl (%rax), %eax\n shrl $24, %eax\n incl %eax\n shll $14, %eax\n leaq _stacks(%rip), %rsp\n addq %rax, %rsp\n"
        "andq $-16, %rsp\n call _secondary\n"
        ".globl _ipi\n_ipi: pushq %rax\n pushq %rcx\n pushq %rdx\n movl $0xfee00020, %eax\n movl (%rax), %eax\n shrl $24, %eax\n"
        "leaq _ipis(%rip), %rcx\n lock incl (%rcx,%rax,4)\n movq _flushva(%rip), %rcx\n invlpg (%rcx)\n movl $0xfee000b0, %eax\n movl $0, (%rax)\n"
        "popq %rdx\n popq %rcx\n popq %rax\n iretq\n");
extern u8 tramp[], tramp_end[], entry64[], ipi[];
__attribute__((used)) volatile u64 flushva;

static u64 seen[4];
static void note(u64 a, u64 b, u64 c, u64 d) { seen[0] = a, seen[1] = b, seen[2] = c, seen[3] = d; } // the first failure

/* every phase: f(cpu, n) on all cores at once */
static void (*volatile job)(int, int);
static void meet(volatile u32 *c, int n, u32 want) { __sync_fetch_and_add(c, 1); while (*c < want) pause_(); (void)n; }
static void one(int k) {
    for (u32 p = 1;; p++) {
        while (phase < p) pause_();
        job(k, ncpu);
        __sync_fetch_and_add(&done, 1);
    }
}
static void lidt(void) {
    struct __attribute__((packed)) { u16 l; u64 b; } d = {4095, (u64)idt};
    __asm__ volatile("lidt %0" ::"m"(d));
}
void secondary(void) {
    AP[0xf0 / 4] = 0x1ff;
    lidt();
    __sync_fetch_and_add(&up, 1);
    __asm__ volatile("sti");
    one(id());
}
static void run(const char *name, void (*f)(int, int)) {
    bad = 0, done = 0, job = f;
    u64 t = rdtsc();
    __sync_fetch_and_add(&phase, 1);
    f(0, ncpu);
    while (done < (u32)ncpu - 1) pause_();
    puts_(bad ? "FAIL " : "ok   "), puts_(name), puts_("  "), dec(bad), puts_("  "), dec((rdtsc() - t) / 1000000), puts_(" ms");
    for (int i = 0; i < 4 && bad; i++) puts_(" "), dec(seen[i]);
    puts_("\n");
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (bad) go++;
}

/* ---- memory order ---- */
static volatile u64 X[64][64] ALIGN;
static void mp(int k, int n) { // a store seen means the ones before it are seen
    if (k == 0)
        for (u64 i = 1; i < 3000000; i++)
            X[i & 31][0] = i, X[40][0] = i, X[(i & 31) + 1][8] = i, X[50][0] = i;
    else if (k == 1)
        for (u64 i = 0; i < 3000000; i++) {
            u64 b = X[50][0], a = X[40][0], c = X[b & 31][0];
            if (a < b || c < b) if (!__sync_fetch_and_add(&bad, 1)) note(b, a, c, i);
        }
}
static volatile u32 sbx[2][64] ALIGN, r[2][64], turn[2][64];
static void sb(int k, int n) { // with a fence between, not both loads may miss the other's store
    if (k > 1) return;
    for (u32 i = 1; i < 200000; i++) {
        sbx[k][0] = i;
        if (i & 1) __asm__ volatile("mfence"); else __asm__ volatile("lock orl $0, (%%rsp)" ::: "memory");
        r[k][0] = sbx[!k][0];
        turn[k][0] = i;
        while (turn[!k][0] < i) ;
        if (!k && r[0][0] < i && r[1][0] < i) __sync_fetch_and_add(&bad, 1);
        turn[k][32] = i;
        while (turn[!k][32] < i) ;
    }
}
/* ---- locked operations ---- */
static volatile u64 cnt[8][8] ALIGN;
static volatile struct { u64 a, b; } wide __attribute__((aligned(16)));
static volatile u32 lk;
static u64 under;
static void locked(int k, int n) {
    for (int i = 0; i < 100000; i++) {
        __asm__ volatile("lock incq %0" : "+m"(cnt[0][0]));
        __asm__ volatile("lock addb $1, %0" : "+m"(cnt[1][0]));
        __sync_fetch_and_add(&cnt[2][0], 3);
        u64 o = cnt[3][0];
        while (!__sync_bool_compare_and_swap(&cnt[3][0], o, o * 5 + 1)) o = cnt[3][0];
        while (__sync_lock_test_and_set(&lk, 1)) pause_();
        under++;
        lk = 0;
        __asm__ volatile("lock adcq $0, %0" : "+m"(cnt[4][0]) :: "cc");
        __asm__ volatile("lock negq %0" : "+m"(cnt[5][0]) :: "cc");
        __asm__ volatile("lock notl %0" : "+m"(cnt[5][4]));
        __asm__ volatile("lock btcl %1, %0" : "+m"(cnt[6][0]) : "r"(k) : "cc");
        u64 a = wide.a, d = wide.b;
        u8 ok;
        do __asm__ volatile("lock cmpxchg16b %0; sete %1" : "+m"(wide), "=q"(ok), "+a"(a), "+d"(d) : "b"(a + 1), "c"(a * 2 + 2) : "cc"); while (!ok);
    }
}
static void locked_check(int k, int n) {
    if (k) return;
    u64 t = 100000ull * n, v = 0;
    for (u64 i = 0; i < t; i++) v = v * 5 + 1;
    u32 b = (cnt[0][0] != t) | (cnt[1][0] != (u8)t) << 1 | (cnt[2][0] != t * 3) << 2 | (cnt[3][0] != v) << 3 | (under != t) << 4 | (wide.a != t) << 5 | (wide.b != t * 2) << 6 |
            (cnt[5][0] != 0) << 7 | ((u32)cnt[5][4] != 0) << 8 | (cnt[6][0] != 0) << 9;
    bad = b;
}
/* ---- locked operations across 16 bytes and across a page: every way to lie there ---- */
static u8 across[3][14][8192] ALIGN;
static u8 *lies(int what, int i) { return across[what][i] + (i < 7 ? 4096 : 2048) - 1 - i % 7; }
static void split(int k, int n) {
    for (int i = 0; i < 14 * 1000; i++) {
        __asm__ volatile("lock addl $0x01000001, %0" : "+m"(*(u32 *)lies(0, i % 14)) :: "cc");
        u64 o = 0x100000001ull;
        __asm__ volatile("lock xaddq %0, %1" : "+r"(o), "+m"(*(u64 *)lies(1, i % 14)) :: "cc");
        u32 a = 0, d = 0;
        u8 ok;
        do {
            u64 w = ((u64)d << 32 | a) + 0x300000005ull;
            __asm__ volatile("lock cmpxchg8b %0; sete %1" : "+m"(*(u64 *)lies(2, i % 14)), "=q"(ok), "+a"(a), "+d"(d) : "b"((u32)w), "c"((u32)(w >> 32)) : "cc");
        } while (!ok);
    }
}
static void split_check(int k, int n) {
    u64 t = 1000ull * n;
    for (int i = 0; i < 14 && !k; i++) {
        u64 v[3] = {*(u32 *)lies(0, i), *(u64 *)lies(1, i), *(u64 *)lies(2, i)}, w[3] = {(u32)(t * 0x01000001), t * 0x100000001ull, t * 0x300000005ull};
        for (int j = 0; j < 3; j++) if (v[j] != w[j]) if (!bad++) note(j, i, v[j], w[j]);
    }
}
/* ---- private data: nothing of another core may show up ---- */
static u64 priv[N][512] ALIGN;
static void private_(int k, int n) {
    u64 *p = priv[k];
    __asm__ volatile("wrmsr" ::"c"(0xc0000101), "a"((u32)(u64)p), "d"(0));
    for (u64 i = 1; i < 3000000; i++) {
        __asm__ volatile("addq $1, %%gs:8; pushq %%gs:8; popq %%gs:16; incl %%gs:24" ::: "memory", "cc");
        if (p[2] != i || (u32)p[3] != (u32)i) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, p[2], p[3]);
    }
}
static void private_hlt(int k, int n) { // the same through exits from the VM
    u64 *p = priv[k];
    for (u64 i = 1; i < 100000; i++) {
        u64 a = i * (k + 1), b = a;
        __asm__ volatile("inb $0x50, %%al; addq $1, %%gs:8; pushq %0; popq %0; cpuid" : "+r"(b) :: "rax", "rbx", "rcx", "rdx", "memory", "cc");
        if (a != b) __sync_fetch_and_add(&bad, 1);
    }
}
/* ---- interrupts ---- */
static void send(int k, int n) {
    u32 before = ipis[(k + 1) % n];
    for (int i = 0; i < 20000; i++) {
        __asm__ volatile("cli");
        AP[0x310 / 4] = ((k + 1) % n) << 24;
        AP[0x300 / 4] = 0x40;
        __asm__ volatile("sti");
        u64 t = rdtsc();
        while (ipis[(k + 1) % n] <= before + i)
            if (rdtsc() - t > 1000000000) { __sync_fetch_and_add(&bad, 1); return; }
    }
}
/* ---- code another core changes ---- */
static u8 code[8192] ALIGN;
static volatile u32 ver, ack[N];
static void smc(int k, int n) {
    u32 (*f)(void) = (void *)(code + 64);
    if (!k)
        for (u32 i = 1; i < 30000; i++) {
            *(volatile u32 *)(code + 65) = i; // mov eax, i
            ver = i;
            for (int j = 1; j < n; j++) while (ack[j] != i) pause_();
        }
    else
        for (u32 i = 1; i < 30000; i++) {
            while (ver != i) f();
            serialize();
            if (f() != i) __sync_fetch_and_add(&bad, 1);
            ack[k] = i;
        }
}
static void mixed(int k, int n) { // code and every core's data in one page, new code all the time
    u8 *p = code + 4096;
    volatile u64 *d = (u64 *)(p + 2048) + k;
    u32 (*f)(void) = (void *)(p + k * 64);
    for (u32 i = 1; i < 30000; i++) {
        p[k * 64] = 0xb8, *(volatile u32 *)(p + k * 64 + 1) = i * 8 + k, p[k * 64 + 5] = 0xc3;
        u32 got = f();
        if (got != i * 8 + k) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, got, i * 8 + k);
        *d = i;
        if (*d != i) __sync_fetch_and_add(&bad, 1);
    }
}
/* Pages that hold code for a moment and are written again, as when Windows reuses memory: each core has code of its own on the page
 * and all run what one of them writes, so cores give the page back while others translate from it. Too few writes to one page for
 * the translator to stop protecting it. */
#define REUSED 2048
static u8 pool[REUSED][4096] ALIGN;
static volatile u32 step[REUSED], met[REUSED];
static void put(u8 *p, u32 v) { p[0] = 0xb8, *(volatile u32 *)(p + 1) = v, p[5] = 0xc3; }
static void expect(int k, u8 *p, u32 v) {
    u32 got = ((u32 (*)(void))(void *)p)();
    if (got != v) if (!__sync_fetch_and_add(&bad, 1)) note(k, p - pool[0], got, v);
}
static void reuse(int k, int n) {
    for (int i = 0; i < REUSED; i++) {
        u8 *p = pool[i], *own = p + 1024 + k * 64;
        u32 v = i * 64 + k;
        int writer = k == i % n, runs = !writer || !(i & 1); // on every other page the writer runs nothing, so it has no claim on it
        for (u32 j = 5; j-- && runs;) { // all at once: a page is given back while other cores translate from it
            put(own, v + (j << 20));
            expect(k, own, v + (j << 20));
        }
        if (writer) {
            put(p, ~i);
            step[i] = 1;
        }
        while (!step[i]) pause_();
        serialize();
        if (runs) {
            expect(k, p, ~i);
            expect(k, own, v);
        }
        __sync_fetch_and_add(&met[i], 1);
        if (writer) {
            while (met[i] < (u32)n) pause_();
            *(volatile u32 *)(p + 1) = i;
            step[i] = 2;
        }
        while (step[i] < 2) pause_();
        serialize();
        if (runs) {
            *(volatile u32 *)(own + 1) = ~v; // first, or translating the other code would protect the page again
            expect(k, own, ~v);
        }
        expect(k, p, i);
    }
}
/* The same in user mode, where the translator takes several blocks of a page at once. Interrupts are off meanwhile. */
__asm__(".globl _in_user, _from_user\n_in_user: pushq %rbx\n pushq %rbp\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n pushfq\n cli\n"
        "movq %rdi, %rax\n movl %esi, %edi\n movl %edx, %esi\n leaq 1f(%rip), %rcx\n movl $2, %r11d\n sysretq\n1: callq *%rax\n syscall\n"
        "_from_user: popfq\n popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbp\n popq %rbx\n retq\n");
void in_user(void (*f)(int, int), int k, int n);
extern u8 from_user[];
static void user_setup(void) {
    wrmsr(0xc0000080, rdmsr(0xc0000080) | 1);
    wrmsr(0xc0000081, 0x8ull << 32 | 0x10ull << 48), wrmsr(0xc0000082, (u64)from_user), wrmsr(0xc0000084, 0x200);
}
static void reuse_user(int k, int n) { user_setup(), in_user(reuse, k, n); }
/* Small functions side by side, 64 to a page, some of them across the end of it; every core rewrites them in several ways and runs
 * those of the others, a few pages at a time and then the next ones. Each has a lock, so each result is known. The second time round
 * the pages have been written often enough that their code checks itself. */
#define SLOTS (1024 * 64)
#define PER 40 // operations of one core before the pages change
static u8 *const field = (u8 *)0x10000000;
static struct { volatile u32 lock; u32 a, b, writer; } slot[SLOTS];
static volatile u32 ops;
static void store4(u8 *p, u32 v, int how) {
    switch (how) {
    case 0: *(volatile u32 *)p = v; break;
    case 1: for (int i = 0; i < 4; i++) ((volatile u8 *)p)[i] = v >> i * 8; break;
    case 2: __asm__ volatile("xchgl %0, %1" : "+r"(v), "+m"(*(u32 *)p)); break;
    case 3: { u32 *f = &v; u8 *d = p; u64 c = 4; __asm__ volatile("rep movsb" : "+S"(f), "+D"(d), "+c"(c) :: "memory"); break; }
    case 4: { u32 o = *(volatile u32 *)p; __asm__ volatile("lock cmpxchgl %2, %1" : "+a"(o), "+m"(*(u32 *)p) : "r"(v) : "cc"); break; }
    default: { u64 o = *(volatile u64 *)p, w = o >> 32 << 32 | v; u32 d = o >> 32, a = o; // the 4 bytes after stay
        __asm__ volatile("lock cmpxchg8b %0" : "+m"(*(u64 *)p), "+a"(a), "+d"(d) : "b"((u32)w), "c"((u32)(w >> 32)) : "cc"); }
    }
}
/* A function whose last bytes are the first of the next 16 KiB: a write elsewhere in there, then one to those bytes. */
#define TAILS 1024
static u8 *const tails = (u8 *)0x18000000;
static volatile u32 at_[TAILS];
static void turn_(int i, u32 v) { while (at_[i] != v) pause_(); serialize(); }
static void tail(int k, int n) {
    for (int i = 0; i < TAILS; i++) {
        u8 *g = tails + (i + 1) * 16384ull, *f = g - 3; // mov eax, imm32 with its upper half in g; ret
        int a = i % n, b = (i / 2 + a + 1) % n;
        if (k == a) {
            put(f, 0x10001 * i);
            expect(k, f, 0x10001 * i);
            if (i & 1) { // more code there, so the page stays protected while the end of f changes
                put(g + 1024, i);
                expect(k, g + 1024, i);
                u16 v = ~i;
                __asm__ volatile("fninit; filds %1; fistps %0" : "=m"(*(u16 *)g) : "m"(v));
                expect(k, f, (u32)(u16)~i << 16 | (u16)i);
            }
            at_[i] = 1;
        }
        if (k == b) {
            turn_(i, 1);
            *(volatile u32 *)(g + 2048) = i;
            *(volatile u16 *)g = i ^ 0x5555;
            at_[i] = 2;
        }
        turn_(i, 2);
        expect(k, f, (u32)(i ^ 0x5555) << 16 | (u16)i);
    }
}
static void tail_user(int k, int n) { user_setup(), in_user(tail, k, n); }
static void churn(int k, int n) {
    static const u8 body[] = {0xb8, 0, 0, 0, 0, 0xeb, 2, 0xcc, 0xcc, 5, 0, 0, 0, 0, 0x85, 0xc0, 0x74, 1, 0x90, 0xc3}; // mov a; jmp; add b; test; jz; nop; ret
    u32 x = 0x9e3779b9u * (k + 1) ^ ops, o;
    while ((o = __sync_fetch_and_add(&ops, 1)) < SLOTS * 4) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        u32 window = o / (PER * n) * 16 * 64, i = (window + (x >> 4) % (16 * 64)) % SLOTS, page = i >> 6;
        u8 *p = field + 4096 + i * 64 - 1 - page % 20; // each way to lie across the end of a page
        while (__sync_lock_test_and_set(&slot[i].lock, 1)) pause_();
        if (slot[i].writer && slot[i].writer != k + 1)
            serialize();
        if (!slot[i].writer || (x & 3) == 0) {
            u32 v = x * 2654435761u;
            if (!slot[i].writer)
                for (u32 j = 0; j < sizeof body; j++) p[j] = body[j];
            if (!slot[i].writer || v & 1) store4(p + 1, slot[i].a = v, (v >> 8) % 6);
            if (!slot[i].writer || !(v & 1)) store4(p + 10, slot[i].b = ~v, (v >> 8) % 6);
            slot[i].writer = k + 1;
        }
        u32 want = slot[i].a + slot[i].b;
        for (int j = 0; j < 2; j++) {
            u32 got = ((u32 (*)(void))(void *)p)();
            if (got != want) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, got, want);
        }
        __sync_lock_release(&slot[i].lock);
    }
}
static void churn_user(int k, int n) { user_setup(), in_user(churn, k, n); }
static void again(int k, int n) { if (!k) { ops = 0; for (int i = 0; i < REUSED; i++) step[i] = met[i] = 0; for (int i = 0; i < TAILS; i++) at_[i] = 0; } }
/* ---- a page table entry changes, with an INVLPG on every core ---- */
static u64 pages[2][512] ALIGN, pt[512] ALIGN;
static void shoot(int k, int n) {
    volatile u64 *v = (u64 *)0x40000000;
    if (!k) {
        for (u32 i = 1; i < 10000; i++) {
            pages[i & 1][0] = i;
            pt[0] = (u64)pages[i & 1] | 3;
            flushva = (u64)v;
            invlpg(v);
            u32 w[N];
            for (int j = 1; j < n; j++) w[j] = ipis[j];
            __asm__ volatile("cli");
            AP[0x300 / 4] = 0xc0040;
            __asm__ volatile("sti");
            for (int j = 1; j < n; j++) while (ipis[j] == w[j]) pause_();
            ver = i;
            for (int j = 1; j < n; j++) while (ack[j] != i) pause_();
        }
    } else
        for (u32 i = 1; i < 10000; i++) {
            while (ver != i) (void)*v;
            u32 got = *v;
            if (got != i) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, got, *v);
            ack[k] = i;
        }
}
/* ---- more address spaces than the TLB has numbers for ---- */
#define ROOTS 40 // more than the emulator keeps, so each one is new to it when its turn comes
static void spaces(int k, int n) {
    u8 *mem = (u8 *)0x1c000000 + (u64)k * ROOTS * 5 * 4096;
    u64 *pml4 = (u64 *)0x1000, *pdp = (u64 *)(pml4[0] & ~4095ull);
    for (int i = 0; i < ROOTS; i++) { // four tables and one page of data, which it has at every address of 2 MiB
        u64 *t = (u64 *)(mem + (u64)i * 5 * 4096);
        for (int j = 0; j < 512; j++) t[j] = pml4[j], t[512 + j] = pdp[j], t[1024 + j] = 0, t[1536 + j] = (u64)(t + 2048) | 3;
        t[0] = (u64)(t + 512) | 7, t[512 + 2] = (u64)(t + 1024) | 3, t[1024] = (u64)(t + 1536) | 3;
        t[2048] = i;
    }
    for (u32 i = 0; i < 20000; i++) { // the address comes again after 256 switches, in another address space
        wrcr3((u64)(mem + (u64)(i % ROOTS) * 5 * 4096));
        u64 got = *(volatile u64 *)(0x80000000ull + (i & 255) * 4096);
        if (got != i % ROOTS) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, got, i % ROOTS);
    }
    wrcr3(0x1000);
}
/* ---- code that another core has translated a moment ago ----
 * Every function is new to all cores. One of them runs it first, the others at once after it, when what they have fetched ahead may
 * still be from before there was any code. LOCK XADD makes Fibonacci numbers, so an instruction that runs twice shows. */
#define FRESH 24000
#define XADDS(i) (18 - (i) % 5)
static u8 *const fresh = (u8 *)0x1e000000; // 128 bytes each
static volatile u32 lead, came[N][32];
static void fresh_make(int k, int n) {
    came[k][0] = 0;
    if (k) return;
    lead = 0;
    for (u32 i = 0; i < FRESH; i++) {
        u8 *p = fresh + i * 128ull;
        for (u32 j = 0; j < XADDS(i); j++) // lock xaddq %rax, (%rdi)
            p[0] = 0xf0, p[1] = 0x48, p[2] = 0x0f, p[3] = 0xc1, p[4] = 0x07, p += 5;
        *p = 0xc3;
    }
}
static void fresh_run(int k, int n) {
    for (u32 i = 0; i < FRESH; i++) {
        u64 a = 0, b = 1, m = 0, r = 1;
        for (u32 j = 0; j < XADDS(i); j++) { u64 t = a; a += b, b = t; }
        int first = (int)(i / 64 % n) == k;
        if (first) { for (int j = 0; j < n; j++) while (came[j][0] < i) ; }
        else while (lead <= i) ;
        __asm__ volatile("call *%2" : "+a"(r), "+m"(m) : "r"(fresh + i * 128ull), "D"(&m) : "memory", "cc");
        if (first) lead = i + 1;
        if (m != a || r != b) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, m, a);
        came[k][0] = i + 1;
    }
}
/* ---- code that another core changes, seen after IRETQ ----
 * CPUID leaves the virtual machine and IRETQ need not, but both serialize. Each page changes once, while the others run it. */
#define CHANGED 2048
static u8 *const changed = (u8 *)0x1f000000;
static volatile u32 told[CHANGED], ran[CHANGED];
static void iret_(void) {
    __asm__ volatile("movq %%rsp, %%rax; pushq $16; pushq %%rax; pushfq; pushq $8; leaq 1f(%%rip), %%rax; pushq %%rax; iretq; 1:" ::: "rax", "memory", "cc");
}
static void change(int k, int n) {
    for (int i = 0; i < CHANGED; i++) {
        u8 *p = changed + i * 4096ull;
        int writer = k == i % n;
        if (writer) put(p, i), told[i] = 1;
        while (!told[i]) ;
        serialize();
        expect(k, p, i);
        __sync_fetch_and_add(&ran[i], 1);
        if (writer) {
            while (ran[i] < (u32)n) ;
            *(volatile u32 *)(p + 1) = ~i;
            told[i] = 2;
        }
        while (told[i] < 2) ((u32 (*)(void))(void *)p)();
        iret_();
        expect(k, p, ~i);
    }
}
/* ---- a jump to code that another core is translating ----
 * All cores loop in one function, for different times. Its call goes to another one, which is new: the first core to get there has
 * it translated and links the two, while the others still run what lies right before the new code. */
#define JOINED 6000
static u8 *const joined = (u8 *)0x1f800000; // 128 bytes each: the new function g, the one with the loop, and h, which g calls
static volatile u32 meets[2][32];
static void joined_make(int k, int n) {
    if (k) return;
    meets[0][0] = meets[1][0] = 0;
    for (u32 i = 0; i < JOINED; i++) {
        u8 *g = joined + i * 128ull, *f = g + 64, *p = g;
        for (int j = 0; j < 5; j++) {
            p[0] = 0xf0, p[1] = 0x48, p[2] = 0x0f, p[3] = 0xc1, p[4] = 0x07, p += 5; // lock xaddq %rax, (%rdi)
            p[0] = 0xe8, *(u32 *)(p + 1) = (u32)(g + 112 - (p + 5)), p += 5;         // call h
        }
        *p = 0xc3;
        p = g + 112, p[0] = 0xf0, p[1] = 0x48, p[2] = 0x0f, p[3] = 0xc1, p[4] = 0x07, p[5] = 0xc3; // h: the same, and ret
        static const u8 body[] = {0x48, 0xff, 0xc9, 0x75, 0xfb,    // 1: decq %rcx; jnz 1b
                                  0x85, 0xf6, 0x74, 0x05,          // testl %esi, %esi; jz 2f
                                  0xe8, 0, 0, 0, 0,                // call g
                                  0xc3};                           // 2: ret
        for (u32 j = 0; j < sizeof body; j++) f[j] = body[j];
        *(u32 *)(f + 10) = (u32)(g - (f + 14));
    }
}
static void joined_run(int k, int n) {
    u32 rnd = 0x9e3779b9u * (k + 1);
    for (u32 i = 0; i < JOINED; i++)
        for (u32 go_on = 0; go_on < 2; go_on++) { // first without the call, so that the loop is there
            u64 m = 0, r = 1, c = 20;
            rnd ^= rnd << 13, rnd ^= rnd >> 17, rnd ^= rnd << 5;
            if (go_on && i % n != (u32)k) c += rnd % 40000;
            __sync_fetch_and_add(&meets[go_on][0], 1);
            while (meets[go_on][0] < (i + 1) * n) ;
            __asm__ volatile("call *%3" : "+a"(r), "+m"(m), "+c"(c) : "r"(joined + i * 128ull + 64), "D"(&m), "S"(go_on) : "memory", "cc");
            if (m != (go_on ? 55 : 0) || r != (go_on ? 34 : 1)) if (!__sync_fetch_and_add(&bad, 1)) note(k, i, m, r);
        }
}
static void reset(int k, int n) { ack[k] = 0; if (!k) ver = 0; }
void start(void) {
    __asm__ volatile("andq $-16, %rsp; call _kmain");
}
void kmain(void) {
    u64 *pml4 = (u64 *)0x1000, *pdp = (u64 *)(pml4[0] & ~4095ull);
    for (int i = 0; i < 512; i++) pd[i] = 0xc0000000ull + ((u64)i << 21) | 0x9b;
    pdp[3] = (u64)pd | 3;
    pml4[0] |= 4, pdp[0] |= 4; // user mode reaches all of the first GiB
    for (u64 *d = (u64 *)(pdp[0] & ~4095ull), i = 0; i < 512; i++) {
        d[i] |= 4;
        if (!(d[i] & 0x80)) for (int j = 0; j < 512; j++) ((u64 *)(d[i] & ~4095ull))[j] |= 4;
    }
    static u64 pd1[512] ALIGN;
    pd1[0] = (u64)pt | 3, pdp[1] = (u64)pd1 | 3, pt[0] = (u64)pages[0] | 3;
    wrcr3(0x1000);
    flushva = 0x40000000;
    u64 h = (u64)ipi;
    u16 cs;
    __asm__("mov %%cs, %0" : "=r"(cs));
    idt[0x40 * 2] = (h & 0xffff) | (u64)cs << 16 | 0x8e00ull << 32 | (h >> 16 & 0xffff) << 48, idt[0x40 * 2 + 1] = h >> 32;
    lidt();
    u8 *t = (u8 *)0x9000;
    for (int i = 0; i < tramp_end - tramp; i++) t[i] = tramp[i];
    u64 *g = (u64 *)(t + 0x120);
    g[0] = 0, g[1] = 0x00af9b000000ffffull, g[2] = 0x00cf93000000ffffull;
    *(u16 *)(t + 0x100) = 23, *(u32 *)(t + 0x102) = (u32)(u64)g;
    *(u32 *)(t + 0x110) = (u32)(u64)entry64, *(u16 *)(t + 0x114) = 8;
    __asm__ volatile("lgdt %0; pushq $8; leaq 1f(%%rip), %%rax; pushq %%rax; lretq; 1: mov $16, %%eax; mov %%eax, %%ss" ::"m"(*(struct __attribute__((packed)) { u16 l; u32 b, c; } *)(t + 0x100)) : "rax");
    idt[0x40 * 2] = (idt[0x40 * 2] & ~0xffff0000ull) | 8 << 16;
    AP[0xf0 / 4] = 0x1ff;
    AP[0x300 / 4] = 0xc4500;
    for (u64 e = rdtsc() + 10000000; rdtsc() < e;) ;
    AP[0x300 / 4] = 0xc4609;
    for (u64 e = rdtsc() + 100000000; rdtsc() < e;) ;
    ncpu = up + 1;
    puts_("cores "), dec(ncpu), puts_("\n");
    __asm__ volatile("sti");
    code[64] = 0xb8, code[69] = 0xc3;
    run("message passing", mp);
    run("store buffering", sb);
    run("locked operations", locked);
    run("their results", locked_check);
    run("locked operations across pages", split);
    run("their results", split_check);
    run("private data", private_);
    run("private data and exits", private_hlt);
    run("interrupts", send);
    run("code changed by another core", smc);
    run("code and data in one page", mixed);
    run("pages used for code again", reuse);
    run("code that ends in the next page", tail);
    run("code everywhere", churn);
    run("", again);
    run("pages used for code again, user", reuse_user);
    run("code that ends in the next page, user", tail_user);
    run("code everywhere, user", churn_user);
    run("", reset);
    run("page table changes", shoot);
    run("more address spaces than ASIDs", spaces);
    run("", fresh_make);
    run("code another core has just translated", fresh_run);
    run("code another core changes, after IRETQ", change);
    run("", joined_make);
    run("a jump to code another core translates", joined_run);
    puts_("failures "), dec(go), puts_("\n");
    quit(go != 0);
}


