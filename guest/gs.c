// SPDX-License-Identifier: GPL-3.0-only
// 4-core GS/KGS, SWAPGS, CR3, MMIO, #PF, SYSCALL/SYSRET, IRETQ and timer interrupt stress test.
// Tests that GS_BASE and KERNEL_GS_BASE never invert or go stale, and that RIP recovery stays exact.
// Run with: build/superfast -p 4 build/gs.x86 (or HPET=1 build/superfast -p 4 build/gs.x86)
#include "guest.h"

#define AP ((volatile u32 *)0xfee00000)
#define HPET_CNT ((volatile u64 *)0xfed000f0)
#define SLOW_MMIO ((volatile u32 *)0x30000000)

#define N 8
#define ALIGN __attribute__((aligned(4096)))

#ifdef GS_LONG
#define ITERS_MAIN 200000ull
#define ITERS_KVA  50000ull
#define ITERS_SMC  10000ull
#define ITERS_EXTRA 20000ull
#else
#define ITERS_MAIN 10000ull
#define ITERS_KVA  4000ull
#define ITERS_SMC  1000ull
#define ITERS_EXTRA 2000ull
#endif

// Selectors:
// 0x00 null
// 0x08 kernel code 64 (DPL 0)
// 0x10 kernel data    (DPL 0)
// 0x18 user data      (DPL 3) -> SYSRET SS = (0x10 + 8) | 3 = 0x1b
// 0x20 user code 64   (DPL 3) -> SYSRET CS = (0x10 + 16) | 3 = 0x23
// 0x28..0x60 TSS slots for up to 8 cores (16 bytes each? Use per-core GDT!)
#define KCS 0x08
#define KDS 0x10
#define UDS 0x1b
#define UCS 0x23
#define TSS_SEL 0x28

#define MSR_EFER   0xc0000080
#define MSR_STAR   0xc0000081
#define MSR_LSTAR  0xc0000082
#define MSR_FMASK  0xc0000084
#define MSR_FSBASE 0xc0000100
#define MSR_GSBASE 0xc0000101
#define MSR_KGS    0xc0000102

#define PTE_P 1ull
#define PTE_W 2ull
#define PTE_U 4ull
#define PTE_G 0x100ull
#define PTE_PS 0x80ull

// Upper-half virtual bases
#define KH_BASE    0xffff800000000000ull // global direct map of first 1 GiB (kernel only)
#define KVAS_VA    0xffff800040000000ull // non-global upper-half code page (switched across CR3)
#define PF_VA      0x0000000040000000ull // user/kernel test page fault address
#define PF_VA2     0x0000000040002000ull // second #PF page (fault right after swapgs)
#define UCODE_VA   0x0000000040010000ull // CPL 3 code page (PTE_U)
#define USTACK_VA  0x0000000040020000ull // CPL 3 stack page (PTE_U)
#define UGS_VA     0x0000000040030000ull // CPL 3 GS base page (PTE_U) — shared base, per-core offset or per-core page!

static volatile u32 up, done, phase, bad, fail_printed;
static volatile int ncpu = 1;
static volatile u32 timer_hits[N];
static volatile u32 pf_hits[N];
static volatile u32 sc_hits[N];

typedef struct __attribute__((aligned(64))) {
    u64 self;       // 0x00: kernel magic (k_gs_va)
    u64 user_rsp;   // 0x08
    u64 kern_rsp;   // 0x10
    u64 id;         // 0x18
    u64 iter;       // 0x20
    u64 in_kern;    // 0x28: 1 while running with kernel GS in GS_BASE, 0 in user GS
    u64 user_gs;    // 0x30
    u64 kern_gs;    // 0x38
    u64 scratch;    // 0x40
    u64 pad[7];
} KgsData;

// Each core's user GS data is a page of its own: it is mapped into that core's user address space by a PTE,
// which can only name a whole page (a 64-byte stride put every core on core 0's page, with the offset in the flags).
typedef struct __attribute__((aligned(4096))) {
    u64 magic;      // 0x00: 0x555345525f475300 | id
    u64 id;         // 0x08
    u64 iter;       // 0x10
    u64 pad[509];
} UgsData;
_Static_assert(sizeof(UgsData) == 4096, "one page per core");

__attribute__((used)) KgsData kgs_data[N] ALIGN;
__attribute__((used)) UgsData ugs_data[N] ALIGN;
__attribute__((used)) u8 kstacks[N][16384] ALIGN;
__attribute__((used)) u8 irq_stacks[N][16384] ALIGN;
__attribute__((used)) u8 ustacks[N][4096] ALIGN;
__attribute__((used)) u8 ucode_page[4096] ALIGN;
__attribute__((used)) u8 pf_backing[N][4096] ALIGN;
__attribute__((used)) u8 pf_backing2[N][4096] ALIGN;

// Per-core GDT & TSS & IDT (shared IDT, per-core GDT/TSS)
typedef struct __attribute__((packed, aligned(64))) {
    u32 rsv0;
    u64 rsp0;
    u64 rsp1;
    u64 rsp2;
    u64 rsv1;
    u64 ist[7];
    u64 rsv2;
    u16 rsv3;
    u16 iomap;
} Tss;

static Tss tss[N] ALIGN;
static u64 gdt[N][16] ALIGN;
static u64 idt[512] ALIGN;

// Per-core page tables so cores can toggle #PF pages and CR3 independently
static u64 pml4_k[N][512] ALIGN;
static u64 pml4_alt[N][512] ALIGN; // alternate CR3 (different CR3, same mappings)
static u64 pml4_s0[N][512] ALIGN;  // KVAS_VA -> kvas_pa0 (non-global)
static u64 pml4_s1[N][512] ALIGN;  // KVAS_VA -> kvas_pa1 (non-global)
static u64 pdp_lo[N][512] ALIGN;
static u64 pdp_hi_g[512] ALIGN;    // global upper half direct map (shared)
static u64 pd_hi_g[512] ALIGN;     // 2 MiB global pages for first 1 GiB
static u64 pdp_hi_s0[N][512] ALIGN;
static u64 pd_hi_s0[N][512] ALIGN;
static u64 pt_hi_s0[N][512] ALIGN;
static u64 pdp_hi_s1[N][512] ALIGN;
static u64 pd_hi_s1[N][512] ALIGN;
static u64 pt_hi_s1[N][512] ALIGN;
static u64 pd_mmio[512] ALIGN;
static u64 pd_lo_u[N][512] ALIGN;
static u64 pt_lo_u[N][512] ALIGN;
static u8 kvas_pa0[4096] ALIGN;
static u8 kvas_pa1[4096] ALIGN;
static u8 smc_page[4096] ALIGN;
static u8 cross_pages[2][4096] ALIGN;
static u8 kva_cross_pages[2][4096] ALIGN;
static u64 pf_saved_pte[N];
static u64 pf_saved_pte2[N];

static int has_hpet;
void *memset(void *d, int c, unsigned long n) { u8 *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { u8 *a = d; const u8 *b = s; while (n--) *a++ = *b++; return d; }
static int id(void) { return AP[8] >> 24; }
static void pause_(void) { __asm__ volatile("pause"); }

static void fail(const char *what, int k, u64 iter, u64 rip, u64 gs, u64 kgs, u64 egs, u64 ekgs) {
    if (__sync_fetch_and_add(&fail_printed, 1) == 0) {
        puts_("FAIL "); puts_(what);
        puts_(" core "); dec(k);
        puts_(" iter "); dec(iter);
        puts_(" rip "); hex(rip);
        puts_(" gs "); hex(gs);
        puts_(" kgs "); hex(kgs);
        puts_(" exp_gs "); hex(egs);
        puts_(" exp_kgs "); hex(ekgs);
        puts_("\n");
    }
    __sync_fetch_and_add(&bad, 1);
}

static void fail_simple(const char *what, int k, u64 iter, u64 got, u64 exp) {
    if (__sync_fetch_and_add(&fail_printed, 1) == 0) {
        puts_("FAIL "); puts_(what);
        puts_(" core "); dec(k);
        puts_(" iter "); dec(iter);
        puts_(" got "); hex(got);
        puts_(" exp "); hex(exp);
        puts_("\n");
    }
    __sync_fetch_and_add(&bad, 1);
}

static void set_idt_gate(int vec, u64 handler) {
    idt[vec * 2] = (handler & 0xffff) | ((u64)KCS << 16) | (0x8e00ull << 32) | ((handler >> 16 & 0xffff) << 48);
    idt[vec * 2 + 1] = handler >> 32;
}

static void load_gdt_tss(int k) {
    u64 *g = gdt[k];
    g[0] = 0;
    g[1] = 0x00af9b000000ffffull; // 0x08 KCS64
    g[2] = 0x00cf93000000ffffull; // 0x10 KDS
    g[3] = 0x00cff3000000ffffull; // 0x18 UDS (0x1b)
    g[4] = 0x00affb000000ffffull; // 0x20 UCS64 (0x23)
    u64 tb = (u64)&tss[k];
    u64 tl = sizeof(Tss) - 1;
    g[5] = (tl & 0xffff) | ((tb & 0xffffff) << 16) | (0x89ull << 40) | (((tb >> 24) & 0xff) << 56);
    g[6] = tb >> 32;
    tss[k].rsp0 = (u64)&irq_stacks[k][16384 - 16];
    tss[k].iomap = sizeof(Tss);

    struct __attribute__((packed)) { u16 l; u64 b; } gdtr = { 16 * 8 - 1, (u64)g };
    __asm__ volatile(
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1: mov $0x10, %%eax\n"
        "mov %%eax, %%ds\n"
        "mov %%eax, %%es\n"
        "mov %%eax, %%ss\n"
        "mov $0x28, %%ax\n"
        "ltr %%ax\n"
        :: "m"(gdtr) : "rax", "memory");
}

static void lidt(void) {
    struct __attribute__((packed)) { u16 l; u64 b; } d = { 4095, (u64)idt };
    __asm__ volatile("lidt %0" :: "m"(d));
}

// Kernel assembly stubs: syscall entry, timer IRQ, #PF handler, iret/sysret trampolines, user code
extern u8 tramp[], tramp_end[], entry64[];
extern u8 lstar_stub[], pf_stub[], timer_stub[], kva_lstar_stub[], kvas_iret_stub[];
extern u8 user_loop_code[], user_loop_code_end[];
extern u8 u_syscall_ret_addr[];
extern u8 k_sysret_rip[];
extern u8 k_iret_rip[];

__attribute__((used)) u64 k_fail_hook_addr;
typedef struct { u64 n, dr6, rip[16]; } TfLog; // #DBs taken at CPL 0
static TfLog tf_log[N] ALIGN;
__attribute__((used)) volatile u64 db_user;
extern u8 db_stub[];

__asm__(
    ".globl _tramp, _tramp_end\n"
    ".code16\n"
    "_tramp: cli\n"
    " movw %cs, %ax\n movw %ax, %ds\n"
    " lgdtl 0x100\n"
    " movl $0x6a0, %eax\n movl %eax, %cr4\n" // PAE | OSFXSR | OSXMMEXCPT | PGE
    " movl $0x1000, %eax\n movl %eax, %cr3\n"
    " movl $0xc0000080, %ecx\n movl $0xd01, %eax\n xorl %edx, %edx\n wrmsr\n" // LME|NXE|SCE
    " movl $0x80010033, %eax\n movl %eax, %cr0\n"
    " ljmpl *0x110\n"
    "_tramp_end:\n"
    ".code64\n"
    ".globl _entry64\n"
    "_entry64:\n"
    " movw $0x10, %ax\n movw %ax, %ds\n movw %ax, %es\n movw %ax, %ss\n"
    " movl $0xfee00020, %eax\n movl (%rax), %eax\n shrl $24, %eax\n"
    " inc %eax\n shll $14, %eax\n"
    " leaq _kstacks(%rip), %rsp\n addq %rax, %rsp\n"
    " andq $-16, %rsp\n call _secondary\n"

    // C-callable helper: enter CPL 3 via SWAPGS + SYSRETQ
    // void enter_user_sysret(u64 user_rip, u64 user_rsp, u64 user_rflags, u64 cr3_to_set)
    // rdi=user_rip, rsi=user_rsp, rdx=user_rflags, rcx=cr3_to_set (0 = no CR3 write)
    ".globl _enter_user_sysret\n"
    "_enter_user_sysret:\n"
    " cli\n"
    " movq %rsp, %gs:0x10\n"     // save kern_rsp
    " movq %rcx, %r8\n"
    " movq %rdi, %rcx\n"         // RCX = user_rip
    " movq %rdx, %r11\n"         // R11 = user_rflags
    " movq %rsi, %rsp\n"         // RSP = user_rsp
    " testq %r8, %r8\n"
    " jz 1f\n"
    " movq %r8, %cr3\n"          // CR3 write right between saving state and swapgs/sysretq!
    "1:\n"
    " swapgs\n"
    " sysretq\n"

    // Variant: SWAPGS *before* CR3 write (Windows KVA shadow style!)
    ".globl _enter_user_swap_cr3_sysret\n"
    "_enter_user_swap_cr3_sysret:\n"
    " cli\n"
    " movq %rsp, %gs:0x10\n"
    " movq %rcx, %r8\n"
    " movq %rdi, %rcx\n"
    " movq %rdx, %r11\n"
    " movq %rsi, %rsp\n"
    " swapgs\n"
    " movq %r8, %cr3\n"
    " sysretq\n"

    // C-callable helper: enter CPL 3 via SWAPGS + IRETQ
    // void enter_user_iret(u64 user_rip, u64 user_rsp, u64 user_rflags, u64 cr3_to_set)
    ".globl _enter_user_iret\n"
    "_enter_user_iret:\n"
    " cli\n"
    " movq %rsp, %gs:0x10\n"
    " testq %rcx, %rcx\n"
    " jz 1f\n"
    " movq %rcx, %cr3\n"
    "1:\n"
    " pushq $0x1b\n"             // SS
    " pushq %rsi\n"              // RSP
    " pushq %rdx\n"              // RFLAGS
    " pushq $0x23\n"             // CS
    " pushq %rdi\n"              // RIP
    " swapgs\n"
    " iretq\n"

    // Variant: enter CPL 3 via SWAPGS + MOV CR3 + IRETQ
    ".globl _enter_user_swap_cr3_iret\n"
    "_enter_user_swap_cr3_iret:\n"
    " cli\n"
    " movq %rsp, %gs:0x10\n"
    " pushq $0x1b\n"
    " pushq %rsi\n"
    " pushq %rdx\n"
    " pushq $0x23\n"
    " pushq %rdi\n"
    " swapgs\n"
    " movq %rcx, %cr3\n"
    " iretq\n"

    // Clean SysV-ABI wrapper:
    // void enter_mode_asm(u64 mode, u64 loops, u64 u_rip, u64 u_rsp, u64 u_flags, u64 c3)
    //   rdi=mode, rsi=loops, rdx=u_rip, rcx=u_rsp, r8=u_flags, r9=c3
    ".globl _enter_mode_asm\n"
    "_enter_mode_asm:\n"
    " pushq %rbx\n pushq %rbp\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    " cli\n"
    " movq %gs:0x18, %rax\n"        // k = kgs_data[k].id
    " leaq _core_return_kstack(%rip), %r10\n"
    " movq %rsp, (%r10,%rax,8)\n"
    " leaq _core_return_rip(%rip), %r10\n"
    " leaq 9f(%rip), %r11\n"
    " movq %r11, (%r10,%rax,8)\n"
    " leaq -128(%rsp), %r10\n"
    " movq %r10, %gs:0x10\n"       // save kernel RSP below saved frame so syscall pushes don't clobber it!
    " movq %rdi, %rax\n"            // mode
    " movq %rsi, %rdi\n"            // user arg0: loops
    " movl $0x40030000, %esi\n"     // user arg1: UGS_VA
    " movq %rdx, %r12\n"            // u_rip
    " movl $0x40000000, %edx\n"     // user arg2: PF_VA
    " movq %rcx, %r13\n"            // u_rsp
    " movq %r8, %r14\n"             // u_flags
    " movq %r9, %r15\n"             // c3
    " cmpq $0, %rax\n"
    " je 1f\n"
    " cmpq $1, %rax\n"
    " je 2f\n"
    " cmpq $2, %rax\n"
    " je 3f\n"
    // mode 3: swapgs; mov cr3, c3; iretq
    " pushq $0x1b\n pushq %r13\n pushq %r14\n pushq $0x23\n pushq %r12\n"
    " swapgs\n"
    " movq %r15, %cr3\n"
    ".globl _k_iret_rip\n"
    "_k_iret_rip:\n"
    " iretq\n"
    // mode 0: swapgs; sysretq
    "1:\n"
    " movq %r12, %rcx\n"
    " movq %r14, %r11\n"
    " movq %r13, %rsp\n"
    " swapgs\n"
    ".globl _k_sysret_rip\n"
    "_k_sysret_rip:\n"
    " sysretq\n"
    // mode 1: swapgs; mov cr3, c3; sysretq
    "2:\n"
    " movq %r12, %rcx\n"
    " movq %r14, %r11\n"
    " movq %r13, %rsp\n"
    " swapgs\n"
    " movq %r15, %cr3\n"
    " sysretq\n"
    // mode 2: swapgs; iretq
    "3:\n"
    " pushq $0x1b\n pushq %r13\n pushq %r14\n pushq $0x23\n pushq %r12\n"
    " swapgs\n"
    " iretq\n"
    "9:\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbp\n popq %rbx\n"
    " ret\n"

    // SYSCALL entry stub (installed at KH_BASE + offset):
    // Immediately does SWAPGS, saves user RSP into gs:[0x08], loads kern RSP from gs:[0x10],
    // calls C handler syscall_c(u64 u_rip, u64 u_rflags, u64 u_rsp, u64 gs_after_swap, u64 kgs_after_swap, u64 fn)
    ".globl _lstar_stub\n"
    "_lstar_stub:\n"
    " swapgs\n"
    " movq %rsp, %gs:0x08\n"     // <-- exact analogue of Windows mov gs:[0x10], rsp!
    " movq %gs:0x10, %rsp\n"     // load kernel RSP
    " pushq %rax\n"
    " pushq %rcx\n"
    " pushq %rdx\n"
    " pushq %rbx\n"
    " pushq %rbp\n"
    " pushq %rsi\n"
    " pushq %rdi\n"
    " pushq %r8\n"
    " pushq %r9\n"
    " pushq %r10\n"
    " pushq %r11\n"
    " pushq %r12\n"
    " pushq %r13\n"
    " pushq %r14\n"
    " pushq %r15\n"
    " movq %rcx, %rdi\n"         // arg0: user RIP
    " movq %r11, %rsi\n"         // arg1: user RFLAGS
    " movq %gs:0x08, %rdx\n"     // arg2: user RSP
    " movl $0xc0000101, %ecx\n rdmsr\n shlq $32, %rdx\n orq %rax, %rdx\n movq %rdx, %r8\n"
    " movl $0xc0000102, %ecx\n rdmsr\n shlq $32, %rdx\n orq %rax, %rdx\n movq %rdx, %r9\n"
    " movq %gs:0x08, %rdx\n"
    " movq %r8, %rcx\n"          // arg3: GS_BASE
    " movq %r9, %r8\n"           // arg4: KGS_BASE
    " movq 112(%rsp), %r9\n"     // arg5: saved RAX (op)
    " subq $8, %rsp\n"           // align 16
    " call _syscall_c\n"
    " addq $8, %rsp\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %r11\n popq %r10\n popq %r9\n popq %r8\n"
    " popq %rdi\n popq %rsi\n popq %rbp\n popq %rbx\n popq %rdx\n popq %rcx\n popq %rax\n"
    " movq %gs:0x08, %rsp\n"
    " swapgs\n"
    " sysretq\n"

    // #PF handler: if CS&3==3, swapgs, check GS/KGS, call pf_c(cr2, err, rip, cs), swapgs, iretq
    ".globl _pf_stub\n"
    "_pf_stub:\n"
    " testq $3, 16(%rsp)\n"
    " jz 1f\n"
    " swapgs\n"
    "1:\n"
    " pushq %rax\n pushq %rcx\n pushq %rdx\n pushq %rsi\n pushq %rdi\n pushq %r8\n pushq %r9\n pushq %r10\n pushq %r11\n"
    " movq %cr2, %rdi\n"
    " movq 72(%rsp), %rsi\n"     // err
    " movq 80(%rsp), %rdx\n"     // rip
    " movq 88(%rsp), %rcx\n"     // cs
    " subq $8, %rsp\n"
    " call _pf_c\n"
    " addq $8, %rsp\n"
    " popq %r11\n popq %r10\n popq %r9\n popq %r8\n popq %rdi\n popq %rsi\n popq %rdx\n popq %rcx\n popq %rax\n"
    " testq $3, 16(%rsp)\n"
    " jz 2f\n"
    " swapgs\n"
    "2:\n"
    " addq $8, %rsp\n"           // pop err
    " iretq\n"

    // Timer IRQ handler: checks CS&3, swaps GS if from CPL 3, verifies GS/KGS via timer_c, EOIs, swaps back, iretq
    ".globl _timer_stub\n"
    "_timer_stub:\n"
    " testq $3, 8(%rsp)\n"
    " jz 1f\n"
    " swapgs\n"
    "1:\n"
    " pushq %rax\n pushq %rcx\n pushq %rdx\n pushq %rsi\n pushq %rdi\n pushq %r8\n pushq %r9\n pushq %r10\n pushq %r11\n"
    " movq 72(%rsp), %rdi\n"     // rip
    " movq 80(%rsp), %rsi\n"     // cs
    " call _timer_c\n"
    " movl $0xfee000b0, %eax\n"
    " movl $0, (%rax)\n"
    " popq %r11\n popq %r10\n popq %r9\n popq %r8\n popq %rdi\n popq %rsi\n popq %rdx\n popq %rcx\n popq %rax\n"
    " testq $3, 8(%rsp)\n"
    " jz 2f\n"
    " swapgs\n"
    "2:\n"
    " iretq\n"

    // #DB: from CPL 3 it is only counted. From CPL 0, r15 points at the core's TfLog.
    ".globl _db_stub\n"
    "_db_stub:\n"
    " testq $3, 8(%rsp)\n"
    " jz 1f\n"
    " lock; incq _db_user(%rip)\n"
    " iretq\n"
    "1:\n"
    " pushq %rax\n pushq %rcx\n"
    " movq (%r15), %rcx\n"
    " andl $15, %ecx\n"
    " movq 16(%rsp), %rax\n"
    " movq %rax, 16(%r15,%rcx,8)\n"
    " movq %dr6, %rax\n"
    " movq %rax, 8(%r15)\n"
    " movl $0xffff0ff0, %eax\n"
    " movq %rax, %dr6\n"
    " incq (%r15)\n"
    " popq %rcx\n popq %rax\n"
    " iretq\n"

    // void tf_steps(TfLog *): sets TF, steps over MOV SS and a CPL 0 SYSCALL whose SFMASK keeps TF, clears TF.
    ".globl _tf_steps, _tf_lstar, _tf1, _tf2, _tf3, _tf4, _tf5, _tf6, _tf7, _tf8\n"
    "_tf_steps:\n"
    " pushq %r15\n pushq %r14\n"
    " movq %rdi, %r15\n"
    " leaq 7f(%rip), %r14\n"
    " movl %ss, %edx\n"
    " pushfq\n orq $0x100, (%rsp)\n popfq\n" // no trap yet
    " nop\n"
    "_tf1: movl %edx, %ss\n" // holds its trap back
    " nop\n"
    "_tf2: syscall\n"
    "7: pushfq\n"
    "_tf6: andq $~0x100, (%rsp)\n"
    "_tf7: popfq\n" // still traps
    "_tf8: nop\n"
    " popq %r14\n popq %r15\n ret\n"
    "_tf_lstar: swapgs\n"
    "_tf3: swapgs\n"
    "_tf4: jmp *%r14\n"
    "_tf5:\n"

    // User-mode code copied to UCODE_VA (position-independent!).
    // On entry: rdi = number of loops, rsi = ugs_va, rdx = pf_va, r12 = mode
    ".globl _user_loop_code, _user_loop_code_end\n"
    "_user_loop_code:\n"
    " movq %rdi, %r13\n"         // loop counter
    " movq %rsi, %r14\n"         // expected ugs_va
    " movq %rdx, %r15\n"         // pf_va
    "1:\n"
    " movq %gs:0x00, %rbx\n"     // must read user magic (not kernel magic, and must not #PF!)
    " movq %rbx, %r8\n"
    " shrq $8, %r8\n"
    " movabsq $0x00555345525f4753, %r9\n"
    " cmpq %r9, %r8\n"
    " jne 9f\n"                  // GS INVERTED IN USER MODE!
    " movq %gs:0x10, %r10\n"
    " incq %r10\n"
    " movq %r10, %gs:0x10\n"
    // Trigger #PF in CPL 3 on every 4th turn
    " testq $3, %r13\n"
    " jnz 2f\n"
    " movq (%r15), %r8\n"
    "2:\n"
    // Check GS again right after #PF
    " movq %gs:0x00, %rbx\n"
    " shrq $8, %rbx\n"
    " cmpq %r9, %rbx\n"
    " jne 9f\n"
    // Syscall back to kernel (rax = 1 for normal, 2 for stop/done)
    " movl $1, %eax\n"
    " syscall\n"
    " decq %r13\n"
    " jnz 1b\n"
    " movl $2, %eax\n"
    " syscall\n"
    " jmp 1b\n"
    "9:\n"                       // user GS mismatch: report via syscall(rax=99)
    " movl $99, %eax\n"
    " syscall\n"
    " hlt\n"
    "_user_loop_code_end:\n"
);

extern void enter_user_sysret(u64 rip, u64 rsp, u64 rflags, u64 cr3);
extern void enter_user_swap_cr3_sysret(u64 rip, u64 rsp, u64 rflags, u64 cr3);
extern void enter_user_iret(u64 rip, u64 rsp, u64 rflags, u64 cr3);
extern void enter_user_swap_cr3_iret(u64 rip, u64 rsp, u64 rflags, u64 cr3);

__attribute__((used)) static volatile u64 core_done_iter[N];
__attribute__((used)) static volatile u64 core_user_exit[N];
__attribute__((used)) volatile u64 core_return_kstack[N];
__attribute__((used)) volatile u64 core_return_rip[N];
__attribute__((used)) static volatile int core_test_mode[N]; // 0: sysret, 1: swap+cr3+sysret, 2: iret, 3: swap+cr3+iret

extern void enter_mode_asm(u64 mode, u64 loops, u64 u_rip, u64 u_rsp, u64 u_flags, u64 c3);

static void check_gs(const char *where, int k, u64 iter, u64 rip, int expect_kern) {
    u64 g = rdmsr(MSR_GSBASE), kg = rdmsr(MSR_KGS);
    u64 ek = kgs_data[k].kern_gs, eu = kgs_data[k].user_gs;
    u64 eg = expect_kern ? ek : eu;
    u64 ekg = expect_kern ? eu : ek;
    if (g != eg || kg != ekg)
        fail(where, k, iter, rip, g, kg, eg, ekg);
}

static void unmap_pf_pages(int k) {
    pt_lo_u[k][(PF_VA >> 12) & 511] = pf_saved_pte[k] & ~PTE_P;
    pt_lo_u[k][(PF_VA2 >> 12) & 511] = pf_saved_pte2[k] & ~PTE_P;
    invlpg((void *)PF_VA);
    invlpg((void *)PF_VA2);
}

void pf_c(u64 cr2, u64 err, u64 rip, u64 cs) {
    int k = id();
    pf_hits[k]++;
    if ((cs & 3) == 3)
        check_gs("pf_from_user", k, kgs_data[k].iter, rip, 1);
    if ((cr2 & ~4095ull) == PF_VA) {
        pt_lo_u[k][(PF_VA >> 12) & 511] = pf_saved_pte[k] | PTE_P | PTE_W | PTE_U;
        invlpg((void *)PF_VA);
        return;
    }
    if ((cr2 & ~4095ull) == PF_VA2) {
        pt_lo_u[k][(PF_VA2 >> 12) & 511] = pf_saved_pte2[k] | PTE_P | PTE_W | PTE_U;
        invlpg((void *)PF_VA2);
        return;
    }
    fail_simple("unexpected_pf", k, kgs_data[k].iter, cr2, rip);
    // Flush stdout line-buffer and print before exiting
    puts_("gs: aborting\n");
    quit(1);
}

void timer_c(u64 rip, u64 cs) {
    int k = id();
    timer_hits[k]++;
    if ((cs & 3) == 3) {
        check_gs("timer_from_user", k, kgs_data[k].iter, rip, 1);
        // Do a CR3 write (same value) and MMIO reads inside IRQ handler!
        u64 c3 = rdcr3();
        wrcr3(c3);
        (void)AP[8];
        if (has_hpet)
            (void)*HPET_CNT;
        check_gs("timer_from_user_post", k, kgs_data[k].iter, rip, 1);
    } else {
        // From kernel: only check if RIP is NOT in the small swapgs..sysretq/iretq window
        if (rip != (u64)k_sysret_rip && rip != (u64)k_iret_rip) {
            u64 g = rdmsr(MSR_GSBASE), kg = rdmsr(MSR_KGS);
            u64 ek = kgs_data[k].kern_gs, eu = kgs_data[k].user_gs;
            if (g != ek || kg != eu)
                fail("timer_from_kern", k, kgs_data[k].iter, rip, g, kg, ek, eu);
        }
    }
}

void syscall_c(u64 u_rip, u64 u_rflags, u64 u_rsp, u64 gs_now, u64 kgs_now, u64 op) {
    int k = id();
    u64 ek = kgs_data[k].kern_gs, eu = kgs_data[k].user_gs;
    sc_hits[k]++;
    u64 it = kgs_data[k].iter++;

    if (op == 99) {
        fail("user_gs_mismatch", k, it, u_rip, gs_now, kgs_now, ek, eu);
        core_user_exit[k] = 1;
        __asm__ volatile("movq %0, %%rsp; jmp *%1" :: "r"(core_return_kstack[k]), "r"(core_return_rip[k]));
    }
    if (gs_now != ek || kgs_now != eu) {
        fail("syscall_entry_gs", k, it, u_rip, gs_now, kgs_now, ek, eu);
    }
    if (op == 2) {
        core_user_exit[k] = 1;
        __asm__ volatile("movq %0, %%rsp; jmp *%1" :: "r"(core_return_kstack[k]), "r"(core_return_rip[k]));
    }

    // Kernel sequence mimicking Windows syscall processing + KVA shadow return:
    // 1. CR3 write (same value)
    u64 c3 = rdcr3();
    wrcr3(c3);
    check_gs("sc_after_cr3_same", k, it, u_rip, 1);

    // 2. CR3 write (other value, back and forth) — mask off KH_BASE!
    u64 alt = ((it & 1) ? (u64)pml4_alt[k] : (u64)pml4_k[k]) & 0x7fffffffffull;
    wrcr3(alt);
    check_gs("sc_after_cr3_alt", k, it, u_rip, 1);

    // 3. MMIO reads (APIC fast, HPET fast, slow MMIO exit)
    volatile u32 ap = AP[8];
    (void)ap;
    if (has_hpet) {
        volatile u64 hp = *HPET_CNT;
        (void)hp;
    }
    if ((it & 31) == 0) {
        volatile u32 sm = *SLOW_MMIO;
        (void)sm;
    }
    check_gs("sc_after_mmio", k, it, u_rip, 1);

    // 4. Kernel #PF on a not-present page whose handler maps it (also leaves PF_VA unmapped for user #PF)
    if ((it & 3) == 0) {
        unmap_pf_pages(k);
        volatile u64 x = *(volatile u64 *)PF_VA2;
        (void)x;
        check_gs("sc_after_pf", k, it, u_rip, 1);
    }

    // 5. Switch back to kernel CR3 if needed, or return via alternate mode
    wrcr3((u64)pml4_k[k] & 0x7fffffffffull);
    check_gs("sc_before_ret", k, it, u_rip, 1);
    (void)u_rflags;
    (void)u_rsp;
}

static void setup_paging_core(int k) {
    // Low identity map (first GiB) via pdp_lo[k]:
    // pdp_lo[k][0] = 0x3000 (shared 2 MiB identity map from main.c, supervisor)
    // pdp_lo[k][1] = pd_lo_u[k] (0x40000000..0x40200000, 4 KiB pages for user code/stack/gs/#PF)
    u64 *pml4 = (u64 *)0x1000;
    u64 *pdp0 = (u64 *)(pml4[0] & ~4095ull);
    pdp_lo[k][0] = pdp0[0];
    pdp_lo[k][1] = (u64)pd_lo_u[k] | PTE_P | PTE_W | PTE_U;
    pdp_lo[k][3] = (u64)pd_mmio | PTE_P | PTE_W;
    pd_lo_u[k][0] = (u64)pt_lo_u[k] | PTE_P | PTE_W | PTE_U;

    pf_saved_pte[k] = (u64)pf_backing[k] | PTE_P | PTE_W | PTE_U;
    pf_saved_pte2[k] = (u64)pf_backing2[k] | PTE_P | PTE_W | PTE_U;
    pt_lo_u[k][(PF_VA >> 12) & 511] = pf_saved_pte[k];
    pt_lo_u[k][(PF_VA2 >> 12) & 511] = pf_saved_pte2[k];
    pt_lo_u[k][(UCODE_VA >> 12) & 511] = (u64)ucode_page | PTE_P | PTE_U;
    pt_lo_u[k][(USTACK_VA >> 12) & 511] = (u64)ustacks[k] | PTE_P | PTE_W | PTE_U;
    pt_lo_u[k][(UGS_VA >> 12) & 511] = (u64)&ugs_data[k] | PTE_P | PTE_W | PTE_U;

    // KVAS_VA non-global page tables: s0 -> kvas_pa0, s1 -> kvas_pa1
    pdp_hi_s0[k][0] = (u64)pdp_hi_g[0]; // copy global direct map
    pdp_hi_s0[k][1] = (u64)pd_hi_s0[k] | PTE_P | PTE_W;
    pd_hi_s0[k][0] = (u64)pt_hi_s0[k] | PTE_P | PTE_W;
    pt_hi_s0[k][0] = (u64)kvas_pa0 | PTE_P | PTE_W; // PTE_G = 0 (non-global!)

    pdp_hi_s1[k][0] = (u64)pdp_hi_g[0];
    pdp_hi_s1[k][1] = (u64)pd_hi_s1[k] | PTE_P | PTE_W;
    pd_hi_s1[k][0] = (u64)pt_hi_s1[k] | PTE_P | PTE_W;
    pt_hi_s1[k][0] = (u64)kvas_pa1 | PTE_P | PTE_W; // PTE_G = 0 (non-global!)

    pml4_k[k][0] = (u64)pdp_lo[k] | PTE_P | PTE_W | PTE_U;
    pml4_k[k][256] = (u64)pdp_hi_g | PTE_P | PTE_W;

    pml4_alt[k][0] = (u64)pdp_lo[k] | PTE_P | PTE_W | PTE_U;
    pml4_alt[k][256] = (u64)pdp_hi_g | PTE_P | PTE_W;

    pml4_s0[k][0] = (u64)pdp_lo[k] | PTE_P | PTE_W | PTE_U;
    pml4_s0[k][256] = (u64)pdp_hi_s0[k] | PTE_P | PTE_W;

    pml4_s1[k][0] = (u64)pdp_lo[k] | PTE_P | PTE_W | PTE_U;
    pml4_s1[k][256] = (u64)pdp_hi_s1[k] | PTE_P | PTE_W;
}

static void setup_cpu_msrs(int k) {
    // Set CR4.PGE
    u64 cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4 | (1ull << 7)));

    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1 | (1ull << 11)); // SCE | NXE
    wrmsr(MSR_STAR, (0x08ull << 32) | (0x10ull << 48));
    wrmsr(MSR_LSTAR, KH_BASE + (u64)lstar_stub);
    wrmsr(MSR_FMASK, 0x4700); // clears TF, IF, DF, AC (sc_mode = 2)

    kgs_data[k].self = (u64)&kgs_data[k];
    kgs_data[k].id = k;
    kgs_data[k].kern_gs = (u64)&kgs_data[k];
    kgs_data[k].user_gs = UGS_VA;
    ugs_data[k].magic = 0x555345525f475300ull | k;
    ugs_data[k].id = k;
    ugs_data[k].iter = 0;

    wrmsr(MSR_GSBASE, (u64)&kgs_data[k]);
    wrmsr(MSR_KGS, UGS_VA);
    wrmsr(MSR_FSBASE, 0x12340000ull + k * 0x1000);
}

static void start_timer(void) {
    AP[0x3e0 / 4] = 0x0b;    // divide by 1
    AP[0x320 / 4] = 0x20040; // periodic, vector 0x40
    AP[0x380 / 4] = 50000;   // ~50 us fast periodic timer
}

static void stop_timer(void) {
    AP[0x320 / 4] = 0x10000; // masked
    AP[0x380 / 4] = 0;
}

// Clean C wrapper for entering user loop
static void enter_mode(int k, int mode, u64 loops) {
    core_user_exit[k] = 0;
    u64 u_rsp = USTACK_VA + 4096 - 16;
    u64 u_flags = 0x202; // IF=1
    u64 c3 = (mode == 1 || mode == 3) ? (u64)pml4_alt[k] : 0;
    enter_mode_asm((u64)mode, loops, UCODE_VA, u_rsp, u_flags, c3);
}

// ---- Test 1: Full SYSCALL/SYSRET/IRETQ + SWAPGS + CR3 + MMIO + #PF + timer IRQ ----
static void test_syscall_loop(int k, int n) {
    (void)n;
    wrcr3((u64)pml4_k[k]);
    setup_cpu_msrs(k);
    start_timer();

    for (int mode = 0; mode < 4 && !bad; mode++) {
        // Test both FMASK=0x4700 (sc_mode=2) and FMASK=0x47ff (sc_mode=1) and FMASK=0x4500 (sc_mode=0)
        if (mode == 0) wrmsr(MSR_FMASK, 0x4700);
        if (mode == 1) wrmsr(MSR_FMASK, 0x47ff);
        if (mode == 2) wrmsr(MSR_FMASK, 0x4700);
        if (mode == 3) wrmsr(MSR_FMASK, 0x47ff);

        enter_mode(k, mode, ITERS_MAIN / 4);
        check_gs("after_user_mode", k, kgs_data[k].iter, (u64)enter_mode, 1);
    }

    stop_timer();
    wrmsr(MSR_FMASK, 0x4700);
}

// ---- Test 2: Non-global upper-half page remapped across MOV CR3 ----
// Under pml4_s0, KVAS_VA maps to kvas_pa0:
//   kvas_pa0+0x00: mov %rdi, %cr3  (0f 22 df)  -> switches to pml4_s1!
//   kvas_pa0+0x03: mov $0x1111, %eax (b8 11 11 00 00)
//   kvas_pa0+0x08: ret (c3)
// Under pml4_s1, KVAS_VA maps to kvas_pa1:
//   kvas_pa1+0x00: mov %rdi, %cr3  (0f 22 df)
//   kvas_pa1+0x03: mov $0x2222, %eax (b8 22 22 00 00)
//   kvas_pa1+0x08: ret (c3)
// If publish_locked pre-links kvas_pa0+0x00's CR3 exit directly to kvas_pa0+0x03,
// calling KVAS_VA(pml4_s1) will return 0x1111 instead of 0x2222!
static void build_kvas_pages(void) {
    u8 p0[] = { 0x0f, 0x22, 0xdf, 0xb8, 0x11, 0x11, 0x00, 0x00, 0xc3 };
    u8 p1[] = { 0x0f, 0x22, 0xdf, 0xb8, 0x22, 0x22, 0x00, 0x00, 0xc3 };
    // Also a second entry at +0x40 that runs swapgs BEFORE returning (so wrong PA leaves GS inverted!)
    u8 p0b[] = { 0x0f, 0x22, 0xdf, 0x0f, 0x01, 0xf8, 0xb8, 0xaa, 0xaa, 0x00, 0x00, 0xc3 };
    u8 p1b[] = { 0x0f, 0x22, 0xdf, 0xb8, 0xbb, 0xbb, 0x00, 0x00, 0xc3 };
    memset(kvas_pa0, 0xcc, 4096);
    memset(kvas_pa1, 0xcc, 4096);
    memcpy(kvas_pa0, p0, sizeof p0);
    memcpy(kvas_pa1, p1, sizeof p1);
    memcpy(kvas_pa0 + 0x40, p0b, sizeof p0b);
    memcpy(kvas_pa1 + 0x40, p1b, sizeof p1b);
    // Target block at +0x03 exists before +0x00 is translated: put a helper at +0x20 that returns directly.
    u8 p0t[] = { 0xb8, 0x33, 0x33, 0x00, 0x00, 0xc3 };
    u8 p1t[] = { 0xb8, 0x44, 0x44, 0x00, 0x00, 0xc3 };
    memcpy(kvas_pa0 + 0x20, p0t, sizeof p0t);
    memcpy(kvas_pa1 + 0x20, p1t, sizeof p1t);
}

static void test_kva_cr3_remap(int k, int n) {
    (void)n;
    u32 (*fn)(u64) = (u32 (*)(u64))KVAS_VA;
    u32 (*fn_sw)(u64) = (u32 (*)(u64))(KVAS_VA + 0x40);
    u32 (*fn_t)(void) = (u32 (*)(void))(KVAS_VA + 0x20);
    setup_cpu_msrs(k);

    for (u64 i = 0; i < ITERS_KVA && !bad; i++) {
        // First warm up KVAS_VA+0x03 in pml4_s0 so publish_locked sees an existing block at (KVAS_VA+0x03, kvas_pa0+0x03)!
        wrcr3((u64)pml4_s0[k]);
        u32 r0 = ((u32 (*)(void))(KVAS_VA + 0x03))();
        if (r0 != 0x1111) {
            fail_simple("kva_warmup_s0", k, i, r0, 0x1111);
            break;
        }
        // Now execute KVAS_VA(pml4_s1): CR3 switches from s0 to s1 mid-page!
        u32 r1 = fn((u64)pml4_s1[k]);
        if (r1 != 0x2222) {
            fail_simple("kva_cr3_remap", k, i, r1, 0x2222);
            break;
        }
        // Check alternate entry: warm up s0+0x43 (which executes SWAPGS!)
        wrcr3((u64)pml4_s0[k]);
        u32 rs0 = ((u32 (*)(void))(KVAS_VA + 0x43))();
        if (rs0 != 0xaaaa) {
            fail_simple("kva_swap_warmup", k, i, rs0, 0xaaaa);
            break;
        }
        // Restore GS
        __asm__ volatile("swapgs");
        // Now call fn_sw(pml4_s1): must run p1b (0xbbbb, NO swapgs!)
        u32 rs1 = fn_sw((u64)pml4_s1[k]);
        if (rs1 != 0xbbbb) {
            fail_simple("kva_swap_cr3_remap", k, i, rs1, 0xbbbb);
            break;
        }
        check_gs("kva_swap_cr3_after", k, i, KVAS_VA + 0x40, 1);

        // Also check direct switch back
        wrcr3((u64)pml4_s0[k]);
        if (fn_t() != 0x3333) {
            fail_simple("kva_t_s0", k, i, fn_t(), 0x3333);
            break;
        }
        wrcr3((u64)pml4_s1[k]);
        if (fn_t() != 0x4444) {
            fail_simple("kva_t_s1", k, i, fn_t(), 0x4444);
            break;
        }
    }
    wrcr3((u64)pml4_k[k]);
}

// ---- Test 3: SMC / hot / stale / revive pressure alongside SWAPGS + CR3 + timer IRQ ----
static void test_smc_swapgs(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    start_timer();
    u8 *p = smc_page + k * 64;
    // swapgs; mov eax, imm; swapgs; ret
    p[0] = 0x0f; p[1] = 0x01; p[2] = 0xf8;
    p[3] = 0xb8; *(volatile u32 *)(p + 4) = 0;
    p[8] = 0x0f; p[9] = 0x01; p[10] = 0xf8;
    p[11] = 0xc3;
    u32 (*f)(void) = (u32 (*)(void))p;
    for (u64 i = 1; i <= ITERS_SMC && !bad; i++) {
        *(volatile u32 *)(p + 4) = (u32)(i * 16 + k);
        u32 got = f();
        if (got != (u32)(i * 16 + k)) {
            fail_simple("smc_ret", k, i, got, i * 16 + k);
            break;
        }
        check_gs("smc_after", k, i, (u64)p, 1);
        if ((i & 15) == 0) {
            u64 c3 = rdcr3();
            wrcr3(c3);
            (void)AP[8];
            if (has_hpet) (void)*HPET_CNT;
        }
    }
    stop_timer();
}

// ---- Test 4: PCID + no-flush CR3 switching alongside SWAPGS + timer IRQ ----
static void test_pcid_swapgs(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    u64 cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    // Must have low 12 bits of CR3 == 0 before setting CR4.PCIDE
    wrcr3((u64)pml4_k[k]);
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4 | (1ull << 17)));
    start_timer();
    for (u64 i = 0; i < ITERS_EXTRA && !bad; i++) {
        u64 pcid_a = (u64)pml4_k[k] | 1ull | ((i & 1) << 63);
        u64 pcid_b = (u64)pml4_alt[k] | 2ull | ((i & 2) ? (1ull << 63) : 0);
        __asm__ volatile("cli; swapgs; mov %0, %%cr3; swapgs; sti" :: "r"(pcid_a) : "memory");
        check_gs("pcid_a", k, i, pcid_a, 1);
        __asm__ volatile("cli; swapgs; mov %0, %%cr3; swapgs; sti" :: "r"(pcid_b) : "memory");
        check_gs("pcid_b", k, i, pcid_b, 1);
        (void)AP[8];
        if (has_hpet) (void)*HPET_CNT;
        // Also test INVPCID type 0 / 1 / 2 occasionally
        if ((i & 255) == 0) {
            struct { u64 pcid, addr; } desc = { 1, (u64)pml4_k[k] };
            __asm__ volatile("invpcid %0, %1" :: "m"(desc), "r"(0ull) : "memory");
            check_gs("invpcid_0", k, i, pcid_b, 1);
        }
    }
    stop_timer();
    // Switch back to PCID 0 and clear CR4.PCIDE
    wrcr3((u64)pml4_k[k]);
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4 & ~(1ull << 17)));
}

// ---- Test 5: Kernel SWAPGS + slow SYSRET/IRET path (TF=1) and STI/POPFQ with pending IRQ ----
static void test_slow_exit_and_irq(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    start_timer();
    // TF=1 forces vm_sysret / vm_iret to take the `slow:` -> EX_INTERP exit right after SWAPGS, and single-steps the user code.
    u64 steps = db_user;
    for (u64 i = 0; i < ITERS_EXTRA / 2 && !bad; i++) {
        // Mode 0 (swapgs; sysretq) with TF=1 in u_flags (0x302 = TF | IF | 2)
        enter_mode_asm(0, 1, UCODE_VA, USTACK_VA + 4096 - 16, 0x302, 0);
        check_gs("slow_sysret_tf", k, i, UCODE_VA, 1);
        // Mode 2 (swapgs; iretq) with TF=1 in u_flags (0x302)
        enter_mode_asm(2, 1, UCODE_VA, USTACK_VA + 4096 - 16, 0x302, 0);
        check_gs("slow_iret_tf", k, i, UCODE_VA, 1);
        // Mode 1 (swapgs; mov cr3; sysretq) with TF=1
        enter_mode_asm(1, 1, UCODE_VA, USTACK_VA + 4096 - 16, 0x302, (u64)pml4_alt[k]);
        check_gs("slow_cr3_sysret_tf", k, i, UCODE_VA, 1);
        // Also POPFQ toggling IF=0->1 right after SWAPGS pair while timer IRQs fire
        __asm__ volatile(
            "cli\n"
            "pushfq\n"
            "popq %%rax\n"
            "orq $0x200, %%rax\n"
            "pushq %%rax\n"
            "swapgs\n"
            "swapgs\n"
            "popfq\n"
            "nop\n"
            ::: "rax", "memory", "cc");
        check_gs("popfq_irq", k, i, 0, 1);
    }
    stop_timer();
    if (!bad && db_user < steps + ITERS_EXTRA)
        fail_simple("user_single_step", k, 0, db_user - steps, ITERS_EXTRA);
}

// ---- Test 5b: single-stepping at CPL 0. Windows' integrity checks run a SYSCALL with TF set and TF left out of SFMASK,
// on an IDT of their own, and count on the #DB that comes before the first instruction at LSTAR. ----
static void test_single_step(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    extern u8 tf1[], tf2[], tf3[], tf4[], tf5[], tf6[], tf7[], tf8[], tf_lstar[];
    extern void tf_steps(TfLog *);
    u8 *want[] = {tf1, tf2, tf_lstar, tf3, tf4, tf6 - 1, tf6, tf7, tf8};
    u64 nwant = sizeof want / sizeof *want;
    wrmsr(MSR_LSTAR, KH_BASE + (u64)tf_lstar);
    wrmsr(MSR_FMASK, 0x4600);
    for (u64 i = 0; i < ITERS_EXTRA && !bad; i++) {
        TfLog *l = &tf_log[k];
        l->n = 0, l->dr6 = 0;
        __asm__ volatile("cli");
        tf_steps(l);
        for (u64 j = 0; j < nwant && j < l->n; j++)
            if ((l->rip[j] & 0x3fffffff) != ((u64)want[j] & 0x3fffffff))
                fail_simple("step_rip", k, j, l->rip[j], (u64)want[j]);
        if (l->n != nwant)
            fail_simple("step_count", k, i, l->n, nwant);
        if (l->dr6 != 0xffff4ff0)
            fail_simple("step_dr6", k, i, l->dr6, 0xffff4ff0);
        check_gs("step_gs", k, i, 0, 1);
    }
    setup_cpu_msrs(k);
}

static void build_cross_pages(void) {
    // Place `swapgs` starting at offset 0xffe (crosses page boundary: 0f 01 | f8)
    memset(cross_pages, 0x90, sizeof cross_pages);
    u8 *at = cross_pages[0] + 0xffe;
    at[0] = 0x0f; at[1] = 0x01; at[2] = 0xf8; // swapgs
    at[3] = 0x0f; at[4] = 0x01; at[5] = 0xf8; // swapgs
    at[6] = 0xc3;                             // ret

    // Also place `swapgs; mov rax, [rdi]; swapgs; ret` at offset 0xffd (mov crosses or follows swapgs)
    u8 *at2 = kva_cross_pages[0] + 0xffa;
    // swapgs (3), mov (%rdi), %rax (3) [crosses? 0xffa+3=0xffd..0x1000], swapgs (3), ret (1)
    at2[0] = 0x0f; at2[1] = 0x01; at2[2] = 0xf8;
    at2[3] = 0x48; at2[4] = 0x8b; at2[5] = 0x07;
    at2[6] = 0x0f; at2[7] = 0x01; at2[8] = 0xf8;
    at2[9] = 0xc3;
}

// ---- Test 6: Cross-page SWAPGS + kernel #PF right after SWAPGS (including in-VM #PF) ----
static void test_cross_page_and_pf(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    start_timer();
    // The code is written once by build_cross_pages() before any core runs: rewriting it here raced
    // with cores already executing it (a late core's memset turned a running swapgs into NOPs).
    u8 *at = cross_pages[0] + 0xffe;
    void (*f)(void) = (void (*)(void))at;
    u8 *at2 = kva_cross_pages[0] + 0xffa;
    u64 (*f2)(u64) = (u64 (*)(u64))at2;

    for (u64 i = 0; i < ITERS_EXTRA && !bad; i++) {
        f();
        check_gs("cross_swapgs", k, i, (u64)at, 1);
        if ((i & 3) == 0) {
            // Trigger #PF right after swapgs (and inside kernel, check GS is swapped back properly!)
            // Wait: pf_c doesn't swapgs when CS&3==0, so we temporarily put KGS=UGS? No, f2 swaps twice!
            // If mov (%rdi), %rax faults, pf_c maps PF_VA2, returns to mov (%rdi), %rax, succeeds,
            // then second swapgs restores GS! If RIP was wrong (re-ran first swapgs!), GS will be inverted!
            unmap_pf_pages(k);
            // Put a known value in pf_backing2 so we can read it
            *(u64 *)pf_backing2[k] = 0xdeadbeefull;
            // Temporarily map UGS_VA as readable in kernel (it already is!)
            // Note: f2 runs with GS=UGS_VA during mov (%rdi), %rax -> #PF -> pf_c -> return to mov!
            // Make sure timer IRQ is masked during f2 so timer_c doesn't expect kernel GS!
            __asm__ volatile("cli");
            u64 v = f2(PF_VA2);
            __asm__ volatile("sti");
            if (v != 0xdeadbeefull)
                fail_simple("cross_pf_val", k, i, v, 0xdeadbeefull);
            check_gs("cross_pf_gs", k, i, (u64)at2, 1);
        }
    }
    stop_timer();
}

// ---- Test 7: Non-global upper-half page with SWAPGS + CR3 switch (NO pre-existing target block) ----
// Checks a real KVA-shadow-like sequence on a non-global page where CR3 changes the page's mapping.
static void test_kva_shadow_same_pa(int k, int n) {
    (void)n;
    setup_cpu_msrs(k);
    // Point both pml4_s0 and pml4_s1 to kvas_pa0 momentarily? No, use a separate offset +0x80 on KVAS_VA
    // Actually keep s0->pa0 and s1->pa1, and test that calling KVAS_VA+0x40 under s0/s1 alternates cleanly.
    // This is tested in test_kva_cr3_remap.
}

static void (*volatile job)(int, int);
static void one(int k) {
    for (u32 p = 1;; p++) {
        while (phase < p) pause_();
        job(k, ncpu);
        __sync_fetch_and_add(&done, 1);
    }
}

void secondary(void) {
    int k = id();
    AP[0xf0 / 4] = 0x1ff;
    load_gdt_tss(k);
    lidt();
    setup_paging_core(k);
    wrcr3((u64)pml4_k[k]);
    __sync_fetch_and_add(&up, 1);
    one(k);
}

static void run(const char *name, void (*f)(int, int)) {
    bad = 0;
    fail_printed = 0;
    done = 0;
    job = f;
    u64 t = rdtsc();
    __sync_fetch_and_add(&phase, 1);
    f(0, ncpu);
    while (done < (u32)ncpu - 1) pause_();
    puts_(bad ? "FAIL " : "ok   ");
    puts_(name);
    puts_("  ");
    dec(bad);
    puts_("  ");
    dec((rdtsc() - t) / 1000000);
    puts_(" ms\n");
    if (bad)
        quit(1);
}

void start(void) {
    __asm__ volatile("andq $-16, %rsp; call _kmain");
}

void kmain(void) {
    // Copy user loop code into its own page
    memcpy(ucode_page, user_loop_code, user_loop_code_end - user_loop_code);

    // Build shared global upper-half direct map (first 1 GiB) and MMIO identity map (3-4 GiB)
    for (int i = 0; i < 512; i++) {
        pd_hi_g[i] = ((u64)i << 21) | PTE_P | PTE_W | PTE_PS | PTE_G;
        pd_mmio[i] = (0xc0000000ull + ((u64)i << 21)) | 0x9b;
    }
    pdp_hi_g[0] = (u64)pd_hi_g | PTE_P | PTE_W;

    build_kvas_pages();
    build_cross_pages();

    // Also map MMIO in boot PML4 (0x1000) so APs can read APIC ID in entry64
    u64 *boot_pml4 = (u64 *)0x1000;
    u64 *boot_pdp = (u64 *)(boot_pml4[0] & ~4095ull);
    boot_pdp[3] = (u64)pd_mmio | PTE_P | PTE_W;

    // Set up BSP GDT/TSS/IDT/paging
    load_gdt_tss(0);
    set_idt_gate(1, KH_BASE + (u64)db_stub);
    set_idt_gate(14, KH_BASE + (u64)pf_stub);
    set_idt_gate(0x40, KH_BASE + (u64)timer_stub);
    lidt();
    setup_paging_core(0);
    wrcr3((u64)pml4_k[0]);

    // Check if HPET is present (enable main counter if so)
    volatile u64 *hpet_cap = (volatile u64 *)0xfed00000;
    if ((*hpet_cap >> 32) != 0 && (*hpet_cap >> 32) != 0xffffffffu) {
        has_hpet = 1;
        *(volatile u64 *)0xfed00010 |= 1; // enable HPET counter
    }

    // Boot APs via INIT-SIPI
    u8 *t = (u8 *)0x9000;
    for (int i = 0; i < tramp_end - tramp; i++) t[i] = tramp[i];
    u64 *g = (u64 *)(t + 0x120);
    g[0] = 0;
    g[1] = 0x00af9b000000ffffull;
    g[2] = 0x00cf93000000ffffull;
    *(u16 *)(t + 0x100) = 23;
    *(u32 *)(t + 0x102) = (u32)(u64)g;
    *(u32 *)(t + 0x110) = (u32)(u64)entry64;
    *(u16 *)(t + 0x114) = 8;

    AP[0xf0 / 4] = 0x1ff;
    AP[0x300 / 4] = 0xc4500;
    for (u64 e = rdtsc() + 10000000; rdtsc() < e;) ;
    AP[0x300 / 4] = 0xc4609;
    for (u64 e = rdtsc() + 100000000; rdtsc() < e;) ;
    ncpu = up + 1;
    puts_("gs: cores "); dec(ncpu);
    puts_(" hpet "); dec(has_hpet);
    puts_("\n");

    run("syscall/sysret/iretq + swapgs + cr3 + mmio + pf + irq", test_syscall_loop);
    run("smc + swapgs + cr3 + irq", test_smc_swapgs);
    run("pcid + no-flush cr3 + swapgs + irq", test_pcid_swapgs);
    run("slow sysret/iretq (TF=1) + popfq + irq", test_slow_exit_and_irq);
    run("single-step, and onto LSTAR", test_single_step);
    run("cross-page swapgs + pf", test_cross_page_and_pf);
    run("kva non-global cr3 remap", test_kva_cr3_remap);

    u64 tot_sc = 0, tot_pf = 0, tot_tm = 0;
    for (int k = 0; k < ncpu; k++)
        tot_sc += sc_hits[k], tot_pf += pf_hits[k], tot_tm += timer_hits[k];
    puts_("gs: syscalls "); dec(tot_sc);
    puts_(" pfs "); dec(tot_pf);
    puts_(" irqs "); dec(tot_tm);
    puts_("\n");
    quit(0);
}
