// SPDX-License-Identifier: GPL-3.0-only
// Prints each encoder's output beside the assembler's text, for llvm-mc to compare.
#include "../src/arm.h"
#include <stdio.h>
#include <string.h>
static u32 buf[4096];
int main(void) {
    p = buf;
    FILE *f = fopen("build/enc.s", "w");
#define C(call, txt) (call, fprintf(f, "%s\n", txt))
    C(addsub(1, 1, 1, 3, 4, 5, LSL, 7), "subs x3,x4,x5,lsl #7");
    C(addsub_i(0, 0, 0, 3, 4, 77, 1), "add w3,w4,#77,lsl #12");
    C(adcsbc(1, 1, 1, 3, 4, 5), "sbcs x3,x4,x5");
    C(logic(1, 2, 0, 3, 4, 5, ASR, 9), "eor x3,x4,x5,asr #9");
    C(logic_i(1, 0, 3, 4, bitmask(0xff00ff00ff00ff00, 1)), "and x3,x4,#0xff00ff00ff00ff00");
    C(logic_i(0, 3, 3, 4, bitmask(0x80000001, 0)), "ands w3,w4,#0x80000001");
    C(logic_i(1, 1, 3, 4, bitmask(0xfffffffffffffff0, 1)), "orr x3,x4,#0xfffffffffffffff0");
    C(logic_i(1, 1, 3, 4, bitmask(0x5555555555555555, 1)), "orr x3,x4,#0x5555555555555555");
    C(lsli(0, 3, 4, 5), "lsl w3,w4,#5");
    C(lsri(1, 3, 4, 5), "lsr x3,x4,#5");
    C(asri(0, 3, 4, 5), "asr w3,w4,#5");
    C(ubfx(3, 4, 8, 8), "ubfx x3,x4,#8,#8");
    C(bfi(3, 4, 8, 8), "bfi x3,x4,#8,#8");
    C(bfi(3, 4, 0, 16), "bfxil x3,x4,#0,#16");
    C(extr(0, 3, 4, 5, 6), "extr w3,w4,w5,#6");
    C(shiftv(1, ROR, 3, 4, 5), "ror x3,x4,x5");
    C(csel(1, 3, 4, 5, LS), "csel x3,x4,x5,ls");
    C(cset(3, CC), "cset w3,cc");
    C(rmif(3, 63, 2), "rmif x3,#63,#2");
    C(madd(1, 3, 4, 5, ZR), "mul x3,x4,x5");
    C(msub(0, 3, 4, 5, 6), "msub w3,w4,w5,w6");
    C(mull(0, 3, 4, 5), "smull x3,w4,w5");
    C(mull(1, 3, 4, 5), "umull x3,w4,w5");
    C(mulh(0, 3, 4, 5), "smulh x3,x4,x5");
    C(mulh(1, 3, 4, 5), "umulh x3,x4,x5");
    C(divr(1, 1, 3, 4, 5), "sdiv x3,x4,x5");
    C(divr(0, 0, 3, 4, 5), "udiv w3,w4,w5");
    C(clz(1, 3, 4), "clz x3,x4");
    C(rbit(0, 3, 4), "rbit w3,w4");
    C(rev(1, 3, 4), "rev x3,x4");
    C(rev(0, 3, 4), "rev w3,w4");
    C(ls_imm(3, 1, 0, 3, 4, 64), "ldr x3,[x4,#64]");
    C(ls_imm(2, 1, 0, 3, 4, -5), "ldur w3,[x4,#-5]");
    C(ls_imm(0, 2, 0, 3, 4, 3), "ldrsb x3,[x4,#3]");
    C(ls_imm(1, 3, 0, 3, 4, 2), "ldrsh w3,[x4,#2]");
    C(ls_imm(2, 2, 0, 3, 4, 4), "ldrsw x3,[x4,#4]");
    C(ls_imm(4, 1, 1, 3, 4, 32), "ldr q3,[x4,#32]");
    C(ls_imm(4, 0, 1, 3, 4, -32), "stur q3,[x4,#-32]");
    C(ls_imm(3, 0, 1, 3, 4, 8), "str d3,[x4,#8]");
    C(ls_imm(2, 1, 1, 3, 4, 8), "ldr s3,[x4,#8]");
    C(ls_reg(3, 1, 0, 3, 4, 5, 1), "ldr x3,[x4,x5,lsl #3]");
    C(ls_reg(0, 0, 0, 3, 4, 5, 0), "strb w3,[x4,x5]");
    C(ls_reg(4, 1, 1, 3, 4, 5, 1), "ldr q3,[x4,x5,lsl #4]");
    C(ls_pre(3, 0, 3, 4, -8), "str x3,[x4,#-8]!");
    C(ls_post(3, 1, 3, 4, 8), "ldr x3,[x4],#8");
    C(env_ls(2, 1, 3, 0x280), "ldr w3,[sp,#0x280]");
    C(lse(3, 0, 3, 4, 5), "ldaddal x3,x4,[x5]");
    C(lse(0, 1, 3, 4, 5), "ldclralb w3,w4,[x5]");
    C(lse(2, 3, 3, 4, 5), "ldsetal w3,w4,[x5]");
    C(lse(1, 8, 3, 4, 5), "swpalh w3,w4,[x5]");
    C(casal(3, 3, 4, 5), "casal x3,x4,[x5]");
    C(casal(0, 3, 4, 5), "casalb w3,w4,[x5]");
    C(ins(3, 3, 1, 4, 0), "mov v3.d[1],v4.d[0]");
    C(ins(1, 3, 5, 4, 2), "mov v3.h[5],v4.h[2]");
    C(insg(1, 3, 5, 4), "mov v3.h[5],w4");
    C(insg(3, 3, 1, 4), "mov v3.d[1],x4");
    C(umov(1, 3, 4, 5), "umov w3,v4.h[5]");
    C(umov(3, 3, 4, 1), "mov x3,v4.d[1]");
    C(vshift(0, 1, 3, 4, 5), "ushr v3.8h,v4.8h,#5");
    C(vshift(1, 2, 3, 4, 31), "sshr v3.4s,v4.4s,#31");
    C(vshift(2, 3, 3, 4, 63), "shl v3.2d,v4.2d,#63");
    fclose(f);
    f = fopen("build/enc.bin", "w");
    for (u32 *q = buf; q < p; q++)
        fprintf(f, "%08x\n", *q);
    fclose(f);
}
