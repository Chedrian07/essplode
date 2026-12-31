// SPDX-License-Identifier: GPL-3.0-only
// A tiny preemptive kernel: 8259s, PIT, local and I/O APIC, HLT, kernel threads and user processes with their own page
// tables, system calls. Ends with a report that superfast (both engines) and QEMU must agree on.
#include "guest.h"
void *memset(void *d, int c, unsigned long n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memcpy(void *d, const void *s, unsigned long n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
static inline u8 inb(u16 p) { u8 v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
typedef struct { u64 r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax, vec, err, rip, cs, rfl, rsp, ss; } Frame;
__asm__(".text\n.p2align 4\n_stubs:\n.set vn,0\n.rept 256\n .p2align 4\n .if !((vn==8)||(vn>=10&&vn<=14)||(vn==17))\n .byte 0x6a,0\n .endif\n .byte 0x68\n .long vn\n jmp common\n .set vn,vn+1\n.endr\n"
        ".p2align 4\ncommon: testb $3,24(%rsp)\n jz 1f\n swapgs\n1: push %rax\n push %rcx\n push %rdx\n push %rbx\n push %rbp\n push %rsi\n push %rdi\n push %r8\n push %r9\n push %r10\n push %r11\n push %r12\n push %r13\n push %r14\n push %r15\n"
        " cld\n mov %rsp,%rdi\n call _trap\n mov %rax,%rsp\n"
        " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %r11\n pop %r10\n pop %r9\n pop %r8\n pop %rdi\n pop %rsi\n pop %rbp\n pop %rbx\n pop %rdx\n pop %rcx\n pop %rax\n add $16,%rsp\n testb $3,8(%rsp)\n jz 1f\n swapgs\n1: iretq\n"
        ".p2align 4\n_sysentry: swapgs\n mov %rsp,%gs:8\n mov %gs:0,%rsp\n push %gs:8\n push %rcx\n push %r11\n sti\n call _syscall\n cli\n pop %r11\n pop %rcx\n pop %rsp\n swapgs\n sysretq\n");
extern char stubs[], sysentry[];
static u64 gdt[8] __attribute__((aligned(16)));
static struct { u16 o0, sel; u8 ist, type; u16 o1; u32 o2, z; } idt[256] __attribute__((aligned(16)));
static struct __attribute__((packed)) { u32 z; u64 rsp[3], z1, ist[7], z2; u16 z3, iomap; } tss;
static struct __attribute__((packed)) { u16 l; u64 b; } ptr;
static u8 stack0[16384] __attribute__((aligned(16)));
#define SAY(...) do { const char *s_[] = {__VA_ARGS__}; for (unsigned i_ = 0; i_ < sizeof s_ / 8; i_++) puts_(s_[i_]); } while (0)

/* pages */
static u8 heap[256][4096] __attribute__((aligned(4096)));
static int nheap;
static void *page(void) { if (nheap == 256) puts_("out of pages\n"), quit(1); return heap[nheap++]; }
static void map(u64 cr3, u64 va, u64 pa, u64 fl) {
    u64 *t = (u64 *)cr3;
    for (int s = 39; s > 12; s -= 9) {
        u64 *e = t + (va >> s & 511);
        if (!(*e & 1)) *e = (u64)page() | 7;
        t = (u64 *)(*e & 0x000ffffffffff000);
    }
    t[va >> 12 & 511] = pa | fl;
}
#define LAPIC 0xffffff8000000000ull
#define IOAPIC 0xffffff8000001000ull
static volatile u32 *const la = (u32 *)LAPIC, *const ioa = (u32 *)IOAPIC;
static void iow(int r, u32 v) { ioa[0] = r, ioa[4] = v; }

/* tasks */
typedef struct { u64 sp, cr3, kstack; int state; u64 wake; } Task; // 0 free, 1 ready, 2 asleep, 3 done
static Task task[16];
static int ntask, cur;
static struct { u64 sp, tmp; } percpu;
static volatile u64 ticks, pit_ticks, pic_ticks, switches, spurious, syscalls, ipis;
static int sched_on;
static Frame *schedule(Frame *f) {
    task[cur].sp = (u64)f;
    for (int k = 1; k <= ntask; k++) {
        int n = (cur + k) % ntask;
        if (n && task[n].state == 2 && ticks >= task[n].wake) task[n].state = 1;
        if (n && task[n].state == 1) {
            if (n != cur) switches++;
            if (task[n].cr3 != task[cur].cr3) wrcr3(task[n].cr3);
            cur = n;
            goto go;
        }
    }
    if (task[0].cr3 != task[cur].cr3) wrcr3(task[0].cr3);
    cur = 0; // idle
go:
    tss.rsp[0] = percpu.sp = task[cur].kstack;
    return (Frame *)task[cur].sp;
}
Frame *trap(Frame *f) {
    switch (f->vec) {
    case 0x20: pic_ticks++; outb(0x20, 0x20); return f;
    case 0x30: pit_ticks++; la[0xb0 / 4] = 0; return f;
    case 0x40: ticks++; la[0xb0 / 4] = 0; return sched_on ? schedule(f) : f;
    case 0x41: ipis++; la[0xb0 / 4] = 0; return f;
    case 0x81: return schedule(f); // a voluntary switch
    case 0xff: spurious++; return f;
    }
    puts_("UNEXPECTED trap "), dec(f->vec), puts_(" err "), hex(f->err), puts_(" rip "), hex(f->rip), puts_(" cr2 "), hex(rdcr2()), putch('\n');
    quit(1);
}
static void yield(void) { __asm__ volatile("int $0x81" ::: "memory"); }
static void sleep_(u64 n) { task[cur].wake = ticks + n; task[cur].state = 2; yield(); }
static void add_task(void *rip, u64 arg, u64 cr3, u64 usp) {
    Task *t = &task[ntask];
    u8 *k = page(); page(); // two adjacent pages
    t->kstack = (u64)k + 8192;
    Frame *f = (Frame *)t->kstack - 1;
    memset(f, 0, sizeof *f);
    f->rip = (u64)rip, f->rdi = arg, f->rfl = 0x202;
    f->cs = usp ? 0x23 : 8, f->ss = usp ? 0x1b : 16, f->rsp = usp ? usp : t->kstack - 8;
    t->sp = (u64)f, t->cr3 = cr3, t->state = 1;
    ntask++;
}

/* work */
static volatile int lock_;
static volatile u64 shared, done;
static u64 results[16];
static void lock(void) { while (__sync_lock_test_and_set(&lock_, 1)) yield(); }
static void unlock(void) { __sync_lock_release(&lock_); }
static u64 mix(u64 x, int n) { for (int i = 0; i < n; i++) x ^= x << 13, x ^= x >> 7, x ^= x << 17, x += i; return x; }
static void finish(int id, u64 v) { lock(); results[id] = v; done++; unlock(); }
static void thread(u64 id) { // unlocked arithmetic, a locked counter, and SSE state the switch does not save: none here
    u64 x = id + 1;
    for (int i = 0; i < 300; i++) {
        x = mix(x, 20000);
        lock(); u64 t = shared; x ^= x >> 1; shared = t + 1; unlock();
    }
    finish(id, x);
    task[cur].state = 3;
    for (;;) yield();
}
static void sleeper(u64 id) {
    u64 n = 0, late = 0;
    for (int i = 0; i < 50; i++) { u64 w = ticks + 3; sleep_(3); n++; late += ticks < w; }
    finish(id, n * 1000 + late);
    task[cur].state = 3;
    for (;;) yield();
}
u64 syscall(u64 n, u64 a, u64 b) {
    syscalls++;
    if (n == 1) return a * 3 + b;
    if (n == 2) { finish(a, b); task[cur].state = 3; for (;;) yield(); }
    if (n == 3) { yield(); return cur; }
    return ~0ull;
}
/* User code, position independent, at the same address in every process: data at 0x40100000, RDI the number. */
__asm__(".p2align 12\n_user: mov %rdi,%rbx\n mov $0x40100000,%rbp\n mov %rbx,(%rbp)\n xor %r12,%r12\n"
        "1: mov $1,%edi\n mov (%rbp),%rsi\n mov %r12,%rdx\n syscall\n mov %rax,(%rbp)\n"
        " mov $2000,%ecx\n2: add %rcx,(%rbp)\n rolq $7,(%rbp)\n dec %rcx\n jnz 2b\n"
        " mov %r12,%rax\n and $255,%eax\n jnz 3f\n mov $3,%edi\n syscall\n"
        "3: inc %r12\n cmp $3000,%r12\n jne 1b\n mov $2,%edi\n mov %rbx,%rsi\n mov (%rbp),%rdx\n syscall\n ud2\n.p2align 12\n");
extern char user[];

static void wait_ticks(volatile u64 *p, u64 n) { u64 t = *p + n; while (*p < t) __asm__ volatile("sti; hlt; cli"); }
void start(void) { __asm__ volatile("mov %0,%%rsp\n jmp _kmain" ::"r"(stack0 + sizeof stack0 - 8)); }
void kmain(void) {
    u64 b = (u64)&tss, cr3 = rdcr3();
    gdt[1] = 0x00af9b000000ffff, gdt[2] = 0x00cf93000000ffff, gdt[3] = 0x00cff3000000ffff, gdt[4] = 0x00affb000000ffff;
    gdt[6] = (sizeof tss - 1) | (b & 0xffffff) << 16 | 0x89ull << 40 | (b >> 24 & 0xff) << 56, gdt[7] = b >> 32;
    tss.iomap = sizeof tss;
    ptr.l = sizeof gdt - 1, ptr.b = (u64)gdt;
    __asm__ volatile("lgdt %0\n push $8\n lea 1f(%%rip),%%rax\n push %%rax\n lretq\n1: mov $16,%%eax\n mov %%eax,%%ss\n mov %%eax,%%ds\n mov %%eax,%%es\n mov $0x30,%%eax\n ltr %%ax" ::"m"(ptr) : "rax");
    for (int i = 0; i < 256; i++) {
        u64 a = (u64)stubs + i * 16;
        idt[i].o0 = a, idt[i].o1 = a >> 16, idt[i].o2 = a >> 32, idt[i].sel = 8, idt[i].type = 0x8e;
    }
    ptr.l = sizeof idt - 1, ptr.b = (u64)idt;
    __asm__ volatile("lidt %0" ::"m"(ptr));
    map(cr3, LAPIC, 0xfee00000, 0x1b), map(cr3, IOAPIC, 0xfec00000, 0x1b);

    /* the old way: PIT through the 8259, through the APIC's LINT0 */
    wrmsr(0x1b, rdmsr(0x1b) | 0x800);
    la[0xf0 / 4] = 0x1ff, la[0x350 / 4] = 0x700;
    outb(0x20, 0x11), outb(0xa0, 0x11), outb(0x21, 0x20), outb(0xa1, 0x28), outb(0x21, 4), outb(0xa1, 2), outb(0x21, 1), outb(0xa1, 1);
    outb(0x21, 0xfe), outb(0xa1, 0xff);
    outb(0x43, 0x34), outb(0x40, 11932 & 255), outb(0x40, 11932 >> 8); // 100 Hz
    wait_ticks(&pic_ticks, 2);
    u64 t0 = rdtsc();
    wait_ticks(&pic_ticks, 10);
    u64 hz = (rdtsc() - t0) * 10;
    outb(0x21, 0xff);
    SAY("8259 and PIT: ", pic_ticks >= 12 && hz > 100000000 ? "ok\n" : "FAIL\n");

    /* the local APIC and the I/O APIC */
    wrmsr(0x1b, rdmsr(0x1b) | 0x800);
    la[0xf0 / 4] = 0x1ff, la[0x80 / 4] = 0, la[0x350 / 4] = 0x10000;
    iow(0x10 + 4 + 1, (la[0x20 / 4] >> 24) << 24), iow(0x10 + 4, 0x30);
    wait_ticks(&pit_ticks, 5);
    SAY("I/O APIC: ", pit_ticks >= 5 ? "ok\n" : "FAIL\n");
    la[0x3e0 / 4] = 0xb, la[0x320 / 4] = 0x10000, la[0x380 / 4] = 0xffffffff;
    wait_ticks(&pit_ticks, 1);
    u32 c0 = la[0x390 / 4];
    wait_ticks(&pit_ticks, 5);
    u32 c1 = la[0x390 / 4], per10ms = (c0 - c1) / 5;
    iow(0x10 + 4, 0x10030);
    SAY("APIC timer counts: ", c0 > c1 && c1 ? "ok\n" : "FAIL\n");
    la[0x300 / 4] = 0x40041; // to itself
    __asm__ volatile("sti; nop; nop; cli");
    SAY("IPI to itself: ", ipis == 1 ? "ok\n" : "FAIL\n");
    __asm__ volatile("mov %0,%%cr8" ::"r"(5ull)); // holds back vectors below 60
    la[0x300 / 4] = 0x40041;
    __asm__ volatile("sti; nop; nop");
    u64 held = ipis;
    __asm__ volatile("mov %0,%%cr8\n nop\n nop\n cli" ::"r"(0ull));
    SAY("task priority: ", held == 1 && ipis == 2 ? "ok\n" : "FAIL\n");

    /* tasks at 1 kHz */
    wrmsr(0xc0000080, rdmsr(0xc0000080) | 1);
    wrmsr(0xc0000081, 8ull << 32 | 0x13ull << 48), wrmsr(0xc0000082, (u64)sysentry), wrmsr(0xc0000084, 0x700);
    wrmsr(0xc0000101, (u64)&percpu), wrmsr(0xc0000102, 0);
    task[0].cr3 = cr3, task[0].state = 1, task[0].kstack = (u64)stack0 + sizeof stack0, ntask = 1;
    for (u64 i = 1; i <= 4; i++) add_task(thread, i, cr3, 0);
    for (u64 i = 5; i <= 6; i++) add_task(sleeper, i, cr3, 0);
    for (u64 i = 7; i <= 9; i++) {
        u64 *p = page();
        memcpy(p, (void *)cr3, 4096);
        u64 *pd = page(), *l1 = (u64 *)(p[0] & ~4095ull);
        memcpy(pd, l1, 4096), p[0] = (u64)pd | 7; // a private PDPT: the user half starts at 1 GiB
        pd[1] = 0;
        map((u64)p, 0x40000000, (u64)user, 5), map((u64)p, 0x40100000, (u64)page(), 7);
        add_task((void *)0x40000000, i, (u64)p, 0x40101000 - 8);
    }
    sched_on = 1;
    la[0x380 / 4] = per10ms / 10, la[0x320 / 4] = 0x20040;
    t0 = ticks;
    while (done < 9) __asm__ volatile("sti; hlt; cli");
    la[0x320 / 4] = 0x10000;
    SAY("tasks: ");
    for (int i = 1; i < 10; i++) hex(results[i]), putch(i < 9 ? ' ' : '\n');
    puts_("locked counter: "), dec(shared), putch('\n');
    puts_("system calls: "), dec(syscalls), putch('\n');
    SAY("preempted: ", switches > 100 ? "ok\n" : "FAIL\n");
    if (inb(0x3fd) & 0x20) for (const char *s = "serial port: ok\n"; *s; s++) outb(0x3f8, *s);
    quit(0);
}
