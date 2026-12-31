// SPDX-License-Identifier: GPL-3.0-only
// Runs test cases under Rosetta 2 (built for x86_64): the reference for the interpreter. Protocol on stdin/stdout:
// u32 count; then count x { State, u32 len, code[16] }, data[64 KiB]; answers count x { State, u64 data hash }.
#include "gen.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
State g_st;
u64 g_host_sp, g_code;
void run_case(void);
__asm__(".text\n.globl _run_case\n_run_case:\n push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n"
        " mov %rsp, _g_host_sp(%rip)\n lea _g_st(%rip), %rax\n"
        " movups 0x88(%rax),%xmm0\n movups 0x98(%rax),%xmm1\n movups 0xa8(%rax),%xmm2\n movups 0xb8(%rax),%xmm3\n"
        " movups 0xc8(%rax),%xmm4\n movups 0xd8(%rax),%xmm5\n movups 0xe8(%rax),%xmm6\n movups 0xf8(%rax),%xmm7\n"
        " movups 0x108(%rax),%xmm8\n movups 0x118(%rax),%xmm9\n movups 0x128(%rax),%xmm10\n movups 0x138(%rax),%xmm11\n"
        " movups 0x148(%rax),%xmm12\n movups 0x158(%rax),%xmm13\n movups 0x168(%rax),%xmm14\n movups 0x178(%rax),%xmm15\n"
#ifdef YMM
        "vinsertf128 $1,464(%rax),%ymm0,%ymm0\n vinsertf128 $1,480(%rax),%ymm1,%ymm1\n vinsertf128 $1,496(%rax),%ymm2,%ymm2\n vinsertf128 $1,512(%rax),%ymm3,%ymm3\n vinsertf128 $1,528(%rax),%ymm4,%ymm4\n vinsertf128 $1,544(%rax),%ymm5,%ymm5\n vinsertf128 $1,560(%rax),%ymm6,%ymm6\n vinsertf128 $1,576(%rax),%ymm7,%ymm7\n vinsertf128 $1,592(%rax),%ymm8,%ymm8\n vinsertf128 $1,608(%rax),%ymm9,%ymm9\n vinsertf128 $1,624(%rax),%ymm10,%ymm10\n vinsertf128 $1,640(%rax),%ymm11,%ymm11\n vinsertf128 $1,656(%rax),%ymm12,%ymm12\n vinsertf128 $1,672(%rax),%ymm13,%ymm13\n vinsertf128 $1,688(%rax),%ymm14,%ymm14\n vinsertf128 $1,704(%rax),%ymm15,%ymm15\n"
#endif
        " movq 392(%rax),%mm0\n movq 400(%rax),%mm1\n movq 408(%rax),%mm2\n movq 416(%rax),%mm3\n"
        " movq 424(%rax),%mm4\n movq 432(%rax),%mm5\n movq 440(%rax),%mm6\n movq 448(%rax),%mm7\n"
        " push 0x80(%rax)\n popf\n"
        " mov 8(%rax),%rcx\n mov 16(%rax),%rdx\n mov 24(%rax),%rbx\n mov 32(%rax),%rsp\n mov 40(%rax),%rbp\n mov 48(%rax),%rsi\n mov 56(%rax),%rdi\n"
        " mov 64(%rax),%r8\n mov 72(%rax),%r9\n mov 80(%rax),%r10\n mov 88(%rax),%r11\n mov 96(%rax),%r12\n mov 104(%rax),%r13\n mov 112(%rax),%r14\n mov 120(%rax),%r15\n"
        " mov (%rax),%rax\n jmp *_g_code(%rip)\n"
        ".globl _run_back\n_run_back:\n"
        " mov %rsp, _g_st+32(%rip)\n mov _g_host_sp(%rip), %rsp\n pushf\n push %rax\n lea _g_st(%rip), %rax\n"
        " mov %rcx,8(%rax)\n mov %rdx,16(%rax)\n mov %rbx,24(%rax)\n mov %rbp,40(%rax)\n mov %rsi,48(%rax)\n mov %rdi,56(%rax)\n"
        " mov %r8,64(%rax)\n mov %r9,72(%rax)\n mov %r10,80(%rax)\n mov %r11,88(%rax)\n mov %r12,96(%rax)\n mov %r13,104(%rax)\n mov %r14,112(%rax)\n mov %r15,120(%rax)\n"
        " movq %mm0,392(%rax)\n movq %mm1,400(%rax)\n movq %mm2,408(%rax)\n movq %mm3,416(%rax)\n"
        " movq %mm4,424(%rax)\n movq %mm5,432(%rax)\n movq %mm6,440(%rax)\n movq %mm7,448(%rax)\n"
        " emms\n"
        " popq (%rax)\n popq 0x80(%rax)\n"
        " movups %xmm0,0x88(%rax)\n movups %xmm1,0x98(%rax)\n movups %xmm2,0xa8(%rax)\n movups %xmm3,0xb8(%rax)\n"
        " movups %xmm4,0xc8(%rax)\n movups %xmm5,0xd8(%rax)\n movups %xmm6,0xe8(%rax)\n movups %xmm7,0xf8(%rax)\n"
        " movups %xmm8,0x108(%rax)\n movups %xmm9,0x118(%rax)\n movups %xmm10,0x128(%rax)\n movups %xmm11,0x138(%rax)\n"
        " movups %xmm12,0x148(%rax)\n movups %xmm13,0x158(%rax)\n movups %xmm14,0x168(%rax)\n movups %xmm15,0x178(%rax)\n"
#ifdef YMM
        "vextractf128 $1,%ymm0,464(%rax)\n vextractf128 $1,%ymm1,480(%rax)\n vextractf128 $1,%ymm2,496(%rax)\n vextractf128 $1,%ymm3,512(%rax)\n vextractf128 $1,%ymm4,528(%rax)\n vextractf128 $1,%ymm5,544(%rax)\n vextractf128 $1,%ymm6,560(%rax)\n vextractf128 $1,%ymm7,576(%rax)\n vextractf128 $1,%ymm8,592(%rax)\n vextractf128 $1,%ymm9,608(%rax)\n vextractf128 $1,%ymm10,624(%rax)\n vextractf128 $1,%ymm11,640(%rax)\n vextractf128 $1,%ymm12,656(%rax)\n vextractf128 $1,%ymm13,672(%rax)\n vextractf128 $1,%ymm14,688(%rax)\n vextractf128 $1,%ymm15,704(%rax)\n vzeroupper\n"
#endif
        " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n ret\n");
extern char run_back[];
static void rdall(void *b, size_t n) {
    for (size_t k = 0; k < n;) {
        ssize_t r = read(0, (char *)b + k, n - k);
        if (r <= 0)
            exit(0);
        k += r;
    }
}
#include <signal.h>
#include <sys/ucontext.h>
static void die(int s, siginfo_t *i, void *u) {
    ucontext_t *c = u;
    fprintf(stderr, "oracle: signal %d at rip %llx address %p rsp %llx\n", s, c->uc_mcontext->__ss.__rip, i->si_addr, c->uc_mcontext->__ss.__rsp);
    for (int k = 0; k < 16; k++)
        fprintf(stderr, " %02x", ((u8 *)(c->uc_mcontext->__ss.__rip & ~63))[k]);
    _exit(1);
}
int main(void) {
    stack_t ss = {.ss_sp = malloc(65536), .ss_size = 65536};
    sigaltstack(&ss, 0);
    struct sigaction sa = {.sa_sigaction = die, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    for (int k = 4; k < 12; k++)
        sigaction(k, &sa, 0);
    u8 *data = mmap((void *)DATA_VA, DATA_SZ, 3, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
    u8 *code = mmap((void *)CODE_VA, 1 << 20, 7, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
    static u8 init[DATA_SZ];
    if (data == MAP_FAILED || code == MAP_FAILED)
        return perror("mmap"), 1;
    for (;;) {
        u32 n;
        rdall(&n, 4);
        State *st = malloc(n * sizeof(State));
        for (u32 k = 0; k < n; k++) {
            u8 b[20];
            rdall(&st[k], sizeof(State));
            rdall(b, 20);
            u32 l = *(u32 *)b;
            u8 *p = code + k * 64;
            memcpy(p, b + 4, l);
            Insn ins;
            x86_decode(&ins, p, l);
            // Rosetta leaves these four flags unchanged on PTEST. Hardware clears them.
            if (ins.op == O_SSE && ins.opc == 0x517)
                st[k].fl &= ~(OF | SF | AF | PF);
            p[l] = 0xff, p[l + 1] = 0x25, memset(p + l + 2, 0, 4); // jmp *0(%rip)
            u64 back = (u64)run_back;
            memcpy(p + l + 6, &back, 8);
        }
        rdall(init, DATA_SZ);
        for (u32 k = 0; k < n; k++) {
            memcpy(data, init, DATA_SZ);
            g_st = st[k];
            g_code = CODE_VA + k * 64;
            run_case();
            u64 h = 0;
            for (int j = 0; j < DATA_SZ / 8; j++)
                h = (h ^ ((u64 *)data)[j]) * 0x100000001b3ull + (h >> 29);
            fwrite(&g_st, sizeof g_st, 1, stdout);
            fwrite(&h, 8, 1, stdout);
        }
        fflush(stdout);
        free(st);
    }
}
