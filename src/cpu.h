// SPDX-License-Identifier: GPL-3.0-only
// CPU state and the interfaces between the decoder, interpreter, MMU, JIT and hypervisor host.
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef unsigned __int128 u128;
typedef __int128 s128;

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI };
enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, TF = 256, IF = 512, DF = 1024, OF = 2048, NT = 1 << 14, RF = 1 << 16, AC = 1 << 18 };
#define STATUS (CF | PF | AF | ZF | SF | OF)
enum { V_DE = 0, V_DB = 1, V_BP = 3, V_UD = 6, V_NM = 7, V_DF = 8, V_TS = 10, V_NP = 11, V_SS = 12, V_GP = 13, V_PF = 14, V_AC = 17, V_XM = 19 };
#define CR0_WP (1u << 16)
#define CR0_PG (1u << 31)
#define EFER_SCE 1
#define EFER_NXE (1u << 11)

typedef union {
    u8 b[16];
    u16 w[8];
    u32 d[4];
    u64 q[2];
    float f[4];
    double lf[2];
} Xmm;
typedef struct __attribute__((packed)) {
    u64 m;
    u16 se; // sign and exponent
} F80;
typedef struct {
    u64 base;
    u32 limit;
    u16 sel, attr;
} Seg;

enum { X87_REFUSED = 25, X87_LATE };
typedef struct CPU {
    /* Written by the code in the VM with fixed offsets (vm.S checks them); ARM x0-x15 and v0-v15 hold r and x. */
    u64 r[16];          // 0x000
    Xmm x[16];          // 0x080
    u64 hregs[16];      // 0x180: ARM x16..x30 and the NZCV at an exit or a fault
    u64 rip;            // 0x200
    u64 nzcv;           // 0x208 canonical flags: ARM NZCV with C = !CF
    u64 pfv, afv;       // 0x210: PF = even parity of pfv's low byte, AF = bit 4 of pfv ^ afv (x26, x27)
    u64 exit, arg;      // 0x220: why the code left the VM
    u64 host_pc;        // 0x230: where vm_enter jumps
    u64 ctx;            // 0x238: ASID << 48 (x25)
    u64 rsp_shadow;     // 0x240: x29
    u64 jc_va;          // 0x248: x28
    u64 ttbr0, ttbr1;   // 0x250: without and with the ASID in bits 48-63
    u64 ntlbi;          // 0x260: TLBI work at the next entry: count of tlbi[], or all ones = everything
    u64 elr, esr, far;  // 0x268
    u32 irq, df;        // 0x280: leave at the next back edge; the direction flag
    u64 fsbase, gsbase; // 0x288
    u64 stack_va;       // 0x298: the in-VM fault handler's stack
    u64 tlbi[32];       // 0x2a0
    u32 sfl;            // 0x3a0: IF, TF, IOPL, NT, AC, ID
    u32 cpl;            // 0x3a4
    u32 intwait;        // 0x3a8: an interrupt waits for IF
    u32 sc_mode;        // 0x3ac: SYSCALL and SYSRET in the VM: 0 no, 1 SFMASK clears all status flags, 2 it keeps them
    u64 kgsbase;        // 0x3b0
    u64 lstar, sfmask;  // 0x3b8
    u16 sc_cs, sc_ss, sr_cs, sr_ss; // 0x3c8: the selectors SYSCALL and SYSRET load
    u64 ctxs[2];        // 0x3d0: ctx for CPL 0 and CPL 3
    Seg seg[6];         // 0x3e0: ES CS SS DS FS GS
    u32 relink;         // 0x440: failed context checks until the next one asks the host for a new link
    u32 tprwait;        // 0x444: priority class (vector >> 4) of the highest interrupt waiting for CR8
    u16 io_port;
    u8 io_size, io_wr;
    u32 io_value;
    u64 pm_offset; // 0x450: ACPI PM timer adjustment, in host ticks
    /* From here on only C uses it. */
    u32 fl;  // status flags at their RFLAGS positions (interpreter's form)
    u32 mxcsr;
    u32 mode;  // 8: 64-bit code, 4 and 2: 32- and 16-bit code, which only the interpreter runs
    u64 cr0, cr2, cr3, cr4, cr8, efer, dr[8];
    u64 star, cstar, pat, apicbase, tscadj, sysenter[3];
    Seg ldt, tr, gdt, idt;
    F80 st[8];           // x87, by physical number
    u16 fcw, fsw;
    u8 ftw;              // one bit a register: not empty
    u64 fip, fdp;
    Xmm yh[16];          // bits 128-255 of the YMM registers
    u64 xcr0;
    u32 no_afp;          // no_afp, for block_env
    u32 avx_slow;        // translated AVX code goes to the interpreter: CR0, CR4 or XCR0 do not allow it now
    /* The mirror of the guest's page tables; the in-VM handler and the host both use it. */
    u64 ramsize;           // RAM from 0
    u64 hi_size;           // RAM from 4 GiB
    u64 rom_pa, rom_size;  // read-only memory
    u64 fb_pa, fb_size;    // the display's memory; moves with its BAR
    u64 memtop;            // ram[] reaches this far, with holes
    u64 root[2];           // engine offsets of the L0 tables for the lower half (the current PCID's) and the upper half
    u64 pool_next, pool_end, pool_free; // unused tables; freed ones are chained through their first word
    u64 slot;              // the current address space's
    u64 eng_ipa;
    u64 code_lo, code_hi;  // outer VA bounds of runtime and translated code
    u64 rs_lo, rs_hi;      // VA range of the shadow return stack
    u32 nlocal;            // jump cache entries for upper-half code that is not global; a CR3 write drops them
    u32 local[1024];
    struct { u64 root, used, cr3; u32 asid; int pcid; } slots[32]; // the address spaces' mirrors; pcid -1: free
    u64 slot_clock;
    struct { u64 top, tab, big, perm; } walks[64]; // rec_check's way down to each 2 MiB; top: the region | the check's number << 48
    u64 nwalk, nrec, nwalked;
    u32 next_asid, asids, nloclinks;
    u32 asid8;             // the TLB tells only 256 ASIDs apart: each slot keeps one, and is flushed when its number here changes
    u64 host;              // the host's address of this structure
    u64 sh_host;           // the host's address of the shared cache
    u64 nfill, nfill_host, nmiss, nlinked_near, nlinked_far, ncr3, nexits, nmmio; // statistics
    u64 npf_in, npf_fb; // guest #PF: delivered in the VM, or handed back to the host
    u64 nwhy[6]; // vm_miss gave up: not canonical or walk failed, no block, second page, local table full
    u64 reloc_vm, reloc_host; // hits at a different VA from the original translation
    int reloc_enabled;
    u8 *ram;               // host pointer; only the host uses it
    void *jmp;
    int halted;          // 1: HLT, 2: stopped for good
    int lastop;          // what interp_step ran
    int shadow;          // STI was the last instruction
    u64 nexc, ninterp;
    int id;              // which core; the first one starts the machine
    u32 lock;            // the interpreter's locked read-modify-write: 1 wanted, 2 read
    u64 lock_pa, lock_v;
    u64 mtrr[256]; // per-core memory type MSRs
    int (*mmio)(struct CPU *, u64 pa, void *buf, int n, int wr);
    u64 (*io)(struct CPU *, u32 port, int n, int wr, u64 v);
    u64 nmmio_fast;
    u64 x87n[27]; // X87STAT=1: x87 instructions alone, runs by length, and at the end the refused ones
    int (*mmio_fast)(struct CPU *, u64, u64 *, int, int);
    u32 rt_link, rt_far; // offsets of vm_link and vm_far in the runtime
    u64 nfar;            // stubs that go through vm_far
    u64 npurge, nforget; // INVLPG of user pages with code: only the page's code forgotten, the address space's
    u8 low0[32];         // by slot: the jump cache may hold lower-half code that ran at CPL 0
} CPU;

static inline __attribute__((always_inline)) int is_mem(CPU *c, u64 pa) { // c->ram + pa is directly addressable (0xa0000 is the VGA bank window)
    return (pa < c->ramsize && !(c->fb_size && pa - 0xa0000 < 0x10000)) || pa - (1ull << 32) < c->hi_size ||
           pa - c->rom_pa < c->rom_size || pa - c->fb_pa < c->fb_size;
}
enum { EX_HALT_ = 0, EX_LINK, EX_MISS, EX_INTERP, EX_IRQ, EX_FAULT, EX_SAVE, EX_STALE, EX_IO, EX_COUNT };

/* ---- decoder ---- */
enum {
    O_UD, O_ALU, O_TEST, O_MOV, O_MOVZX, O_MOVSX, O_LEA, O_XCHG, O_PUSH, O_POP, O_INC, O_DEC, O_NOT, O_NEG, O_MUL, O_IMUL1,
    O_DIV, O_IDIV, O_IMUL, O_SHIFT, O_SHLD, O_SHRD, O_JCC, O_JMP, O_CALL, O_JMPI, O_CALLI, O_RET, O_SETCC, O_CMOV, O_CBW,
    O_CWD, O_BT, O_BSF, O_BSR, O_BSWAP, O_XADD, O_CMPXCHG, O_CMPXCHG16B, O_MOVS, O_STOS, O_LODS, O_SCAS, O_CMPS, O_LEAVE,
    O_CLC, O_STC, O_CMC, O_CLD, O_STD, O_LAHF, O_SAHF, O_PUSHF, O_POPF, O_LOOP, O_NOP, O_SSE, O_SYS, O_X87,
    O_AVX // opc: the number of the SSE form; sub: VEX.vvvv, an operand if ssz is set; only the interpreter runs it
};
enum { K_NONE, K_REG, K_RM, K_IMM, K_CL };
enum { ADD, OR, ADC, SBB, AND, SUB, XOR, CMP };
typedef struct {
    u8 len, op, sub; // sub: ALU operation, shift kind, condition code, LOOP kind
    u8 osz, ssz;     // operand size in bytes; source size of MOVZX/MOVSX
    u8 dk, sk;       // operand kinds
    u8 reg, rm, mem, rip, asz;
    s8 base, index;
    u8 scale, seg;   // seg: 0, or 4 FS / 5 GS
    u8 lock, rep, rex, sg; // sg: the segment of the memory operand outside 64-bit code
    u8 vex;          // O_AVX: 1 for 256 bits, 2 for VEX.W
    u16 opc;         // opcode (0x100: 0F map); for SSE: prefix index << 8 | opcode, prefix 0 none, 1 66, 2 F3, 3 F2
    s64 disp, imm;
} Insn;
int x86_decode_mode(Insn *i, const u8 *p, int avail, int mode);
int x86_decode(Insn *i, const u8 *p, int avail); // length, 0: more bytes needed (avail < 15), -1: longer than 15

enum { MAXCPU = 8 };

/* ---- MMU (mmu.h is shared with the code in the VM) ---- */
int mmu_translate(CPU *c, u64 va, int wr, int user, int fetch, u64 *pa); // 0, or 0x100 | #PF error code, 0x200: non-canonical
void mmu_reset(CPU *c);               // drops every translation
void mmu_invpcid(CPU *c, int type, int pcid, u64 va); // INVPCID types 0-3
void mmu_cr3(CPU *c, u64 v);          // MOV to CR3: keeps global pages, and other PCIDs' translations
void mmu_invlpg(CPU *c, u64 va);
void mmu_set_cpl(CPU *c);
extern _Thread_local int mmu_local;
extern void (*mmu_on_flush)(CPU *c, int kind);  // 0: other lower-half translations, 1: also the upper half, 2: contexts are reused, 5: CR0.EM or TS
extern void (*mmu_on_invlpg)(CPU *c, u64 va);   // one page's translation may have changed
/* The host or the interpreter is about to write guest RAM: code made from it dies, on every core, and none is made from
 * it until mmu_written. */
extern void (*mmu_on_write)(CPU *c, u64 pa, int n);
extern void (*mmu_written)(void);
extern void (*mmu_waiting)(void); // called again and again while a core waits for another in the middle of an instruction
typedef u16 __attribute__((aligned(1))) u16_;
typedef u32 __attribute__((aligned(1))) u32_;
typedef u64 __attribute__((aligned(1))) u64_;
static inline void ram_copy(void *d, const void *s, int n) { // the usual sizes in one access, as other cores see it
    switch (n) {
    case 1: *(volatile u8 *)d = *(volatile const u8 *)s; return;
    case 2: *(volatile u16_ *)d = *(volatile const u16_ *)s; return;
    case 4: *(volatile u32_ *)d = *(volatile const u32_ *)s; return;
    case 8: *(volatile u64_ *)d = *(volatile const u64_ *)s; return;
    }
    __builtin_memcpy(d, s, (size_t)n);
}
static inline void ram_write(CPU *c, u64 pa, const void *b, int n) {
    if (mmu_on_write)
        mmu_on_write(c, pa, n);
    ram_copy(c->ram + pa, b, n);
    if (mmu_written)
        mmu_written();
}

/* ---- interpreter ---- */
void cpu_reset(CPU *c);
int avx_dst(const Insn *i); // the XMM register that an O_AVX writes, and so loses its upper half, or -1
extern u32 mmu_asids;  // how many ASIDs the TLB tells apart (hv.c asks)
extern int no_afp;     // the chip has no FEAT_AFP (M1, M2, probably M3), or SF_NOAFP=1: FPCR.AH, NEP and FIZ do nothing
extern int interp_avx; // XSAVE, YMM state, AVX, AVX2, FMA and F16C; otherwise #UD. 1: only XSAVE is in CPUID, 2: all of them, for 64-bit code (SF_AVX; 2 by default, 0 without FEAT_AFP)
extern int interp_sha; // SHA-NI (CPUID leaf 7 EBX bit 29); 1 by default, 0 with SF_SHA=0
static inline int is_sha_opc(int op) { return (op >= 0x4c8 && op <= 0x4cd) || op == 0x8cc; }
int interp_step(CPU *c); // one instruction (REP: one iteration at a time until done), exceptions delivered; 1 if halted
int cpu_fetch(CPU *c, u64 va, u8 *buf, u64 *pa0, u64 *pa1); // up to 15 bytes; < 0: fault (-err)
void cpu_exception(CPU *c, int vec, int err); // err < 0: no error code
u64 get_rflags(CPU *c);
void set_rflags(CPU *c, u64 v);
void flags_to_arm(CPU *c); // fl -> nzcv, pfv, afv
void flags_to_x86(CPU *c); // the other way

extern int pc_hyperv;
int pc_hv_msr(CPU *c, u32 m, u64 *v, int write);
u64 pc_tscdeadline_rd(CPU *c);
void pc_tscdeadline(CPU *c, u64 v);

/* ---- JIT ---- */
void jit_init(CPU *c);
void jit_reset(CPU *c);
void jit_reset_heat(CPU *c); // single-core test, keep the code cache
void jit_run(CPU *c);
/* A core that is out neither runs translated code nor touches its blocks, so others need not wait for it. */
void jit_out(void);
void jit_in(void);
void jit_poll(CPU *c);      // deals with the other cores' writes to code
void jit_remap(void);       // physical memory moved: the other cores drop their page mappings
void jit_stats(void);
extern int jit_trace, jit_tso;

/* ---- hypervisor host ---- */
extern CPU *cpus[MAXCPU];
extern int ncpu;
CPU *hv_init(u64 ramsize);  // the VM and the first core, on its thread
CPU *hv_cpu(int id);        // another core, on its own thread
void hv_map(CPU *c, u64 pa, u64 size, int kind); // memory at pa: 0 gone, 1 read-only, 2 RAM
void cpu_reset_real(CPU *c); // the state of the hardware's reset
u64 hv_enter(CPU *c);
void hv_wp(CPU *c, u64 pa, int on); // write-protect the 16 KiB granule at pa
void hv_kick(void); // every core leaves the VM
u64 host_ns(void);
extern int hv_gs; // log2 of the smallest piece hv_wp protects
void prof_print(void);
extern int hv_cpu_limit; // SF_CPU_LIMIT: percent of wall time each vCPU may run, 10 to 100
void hv_throttle(CPU *c);
