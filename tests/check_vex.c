// SPDX-License-Identifier: GPL-3.0-only
// VEX decoding: BMI/BMI2 decodes as O_SSE, the 128-bit AVX forms as O_AVX, and every 256-bit, AVX2 and FMA form is still
// O_UD. Encodings verified against clang's assembler (-target x86_64, -march=x86-64-v3). check_avx.c tests the results.
#include "../src/cpu.h"
#include <stdio.h>
#include <string.h>
typedef struct {
    const char *n;
    u8 b[6];
    int len; // bytes of the encoding; for O_UD cases the decoder may report a shorter length
    int op, opc; // opc < 0: not checked
} Case;
static int bad;
static void t(const Case *c) {
    Insn i;
    u8 buf[16];
    memset(buf, 0xf4, sizeof buf);
    memcpy(buf, c->b, c->len);
    int l = x86_decode(&i, buf, sizeof buf);
    if (l <= 0 || i.op != c->op || (c->opc >= 0 && i.opc != c->opc) || (c->op != O_UD && l != c->len)) {
        printf("FAIL %s: len %d op %d opc %03x, want op %d opc %03x len %d\n", c->n, l, i.op, i.opc, c->op, c->opc, c->len);
        bad++;
    }
}
static const Case ok[] = { // BMI1/BMI2 through VEX, and the legacy SSE forms AVX would sit next to
    {"ANDN eax,ebx,ecx", {0xc4, 0xe2, 0x60, 0xf2, 0xc1}, 5, O_SSE, 0x10f2},
    {"BLSI eax,ebx", {0xc4, 0xe2, 0x78, 0xf3, 0xdb}, 5, O_SSE, 0x10f3},
    {"PDEP eax,ebx,ecx", {0xc4, 0xe2, 0x63, 0xf5, 0xc1}, 5, O_SSE, 0x13f5},
    {"PEXT eax,ebx,ecx", {0xc4, 0xe2, 0x62, 0xf5, 0xc1}, 5, O_SSE, 0x12f5},
    {"BZHI eax,ebx,ecx", {0xc4, 0xe2, 0x70, 0xf5, 0xc3}, 5, O_SSE, 0x10f5},
    {"SHLX eax,ebx,ecx", {0xc4, 0xe2, 0x71, 0xf7, 0xc3}, 5, O_SSE, 0x11f7},
    {"SARX eax,ebx,ecx", {0xc4, 0xe2, 0x72, 0xf7, 0xc3}, 5, O_SSE, 0x12f7},
    {"SHRX eax,ebx,ecx", {0xc4, 0xe2, 0x73, 0xf7, 0xc3}, 5, O_SSE, 0x13f7},
    {"BEXTR eax,ebx,ecx", {0xc4, 0xe2, 0x70, 0xf7, 0xc3}, 5, O_SSE, 0x10f7},
    {"RORX eax,ebx,5", {0xc4, 0xe3, 0x7b, 0xf0, 0xc3, 0x05}, 6, O_SSE, 0x13f0},
    {"ADDPS xmm0,xmm1", {0x0f, 0x58, 0xc1}, 3, O_SSE, 0x058},
    {"PXOR xmm0,xmm0", {0x66, 0x0f, 0xef, 0xc0}, 4, O_SSE, 0x1ef},
};
static const Case avx[] = { // AVX, AVX2 and FMA
    {"VADDPS xmm0,xmm1,xmm2", {0xc5, 0xf0, 0x58, 0xc2}, 4, O_AVX, 0x058},
    {"VMOVAPS xmm0,[rbx]", {0xc5, 0xf8, 0x28, 0x03}, 4, O_AVX, 0x028},
    {"VMOVSS xmm0,xmm1,xmm2", {0xc5, 0xf2, 0x10, 0xc2}, 4, O_AVX, 0x210},
    {"VXORPS xmm0,xmm0,xmm0", {0xc5, 0xf8, 0x57, 0xc0}, 4, O_AVX, 0x057},
    {"VZEROUPPER", {0xc5, 0xf8, 0x77}, 3, O_AVX, 0x077},
    {"VZEROALL", {0xc5, 0xfc, 0x77}, 3, O_AVX, 0x077},
    {"VADDSS xmm0,xmm1,xmm2, L ignored", {0xc5, 0xf6, 0x58, 0xc2}, 4, O_AVX, 0x258},
    {"VPSHUFB xmm8,xmm9,[r10]", {0xc4, 0x42, 0x31, 0x00, 0x02}, 5, O_AVX, 0x500},
    {"VPSRLD xmm1,xmm2,5", {0xc5, 0xf1, 0x72, 0xd2, 0x05}, 5, O_AVX, 0x172},
    {"VPINSRQ xmm0,xmm1,rax,1", {0xc4, 0xe3, 0xf1, 0x22, 0xc0, 0x01}, 6, O_AVX, 0x922},
    {"VBROADCASTSS xmm0,[rbx]", {0xc4, 0xe2, 0x79, 0x18, 0x03}, 5, O_AVX, 0x518},
    {"VBLENDVPS xmm0,xmm1,xmm2,xmm3", {0xc4, 0xe3, 0x71, 0x4a, 0xc2, 0x30}, 6, O_AVX, 0x94a},
    {"VPBROADCASTD xmm0,xmm1", {0xc4, 0xe2, 0x79, 0x58, 0xc1}, 5, O_AVX, 0x558},
    {"VFMADD231SS xmm0,xmm1,xmm2", {0xc4, 0xe2, 0x71, 0xb9, 0xc2}, 5, O_AVX, 0x5b9},
    {"VADDPS ymm0,ymm1,ymm2", {0xc5, 0xf4, 0x58, 0xc2}, 4, O_AVX, 0x058},
    {"VMOVAPS ymm0,[rbx]", {0xc5, 0xfc, 0x28, 0x03}, 4, O_AVX, 0x028},
    {"VPADDD ymm0,ymm1,ymm2", {0xc5, 0xf5, 0xfe, 0xc2}, 4, O_AVX, 0x1fe},
    {"VMOVMSKPS eax,ymm0", {0xc5, 0xfc, 0x50, 0xc0}, 4, O_AVX, 0x050},
    {"VBROADCASTSS ymm0,[rbx]", {0xc4, 0xe2, 0x7d, 0x18, 0x03}, 5, O_AVX, 0x518},
    {"VPERM2F128 ymm0,ymm2,ymm3,1", {0xc4, 0xe3, 0x6d, 0x06, 0xc3, 0x01}, 6, O_AVX, 0x906},
    {"VPERMD ymm0,ymm1,[rbx]", {0xc4, 0xe2, 0x75, 0x36, 0x03}, 5, O_AVX, 0x536},
    {"VPERMPS ymm0,ymm1,ymm2", {0xc4, 0xe2, 0x75, 0x16, 0xc2}, 5, O_AVX, 0x516},
    {"VMASKMOVPS ymm0,ymm1,[rbx]", {0xc4, 0xe2, 0x75, 0x2c, 0x03}, 5, O_AVX, 0x52c},
    {"VINSERTF128 ymm0,ymm1,xmm2,0", {0xc4, 0xe3, 0x75, 0x18, 0xc2, 0x00}, 6, O_AVX, 0x918},
    {"VEXTRACTF128 xmm0,ymm2,0", {0xc4, 0xe3, 0x7d, 0x19, 0xd0, 0x00}, 6, O_AVX, 0x919},
    {"VEXTRACTI128 xmm0,ymm1,1", {0xc4, 0xe3, 0x7d, 0x39, 0xc8, 0x01}, 6, O_AVX, 0x939},
    {"VGATHERDPS ymm0,[rbx+ymm1*4],ymm0", {0xc4, 0xe2, 0x7d, 0x92, 0x04, 0x8b}, 6, O_AVX, 0x592},
    {"VFMADD231PS ymm0,ymm1,ymm2", {0xc4, 0xe2, 0x75, 0xb8, 0xc2}, 5, O_AVX, 0x5b8},
};
static const Case ud[] = { // encodings that are not valid
    {"VMOVAPS with VEX.vvvv", {0xc5, 0xf0, 0x28, 0x03}, 4, O_UD, -1},
    {"66 before VEX", {0x66, 0xc5, 0xf0, 0x58, 0xc2}, 5, O_UD, -1},
    {"LOCK before VEX", {0xf0, 0xc5, 0xf0, 0x58, 0x03}, 5, O_UD, -1},
    {"REX before VEX", {0x48, 0xc5, 0xf0, 0x58, 0xc2}, 5, O_UD, -1},
    {"PADDD on MMX registers has no VEX form", {0xc5, 0xf0, 0xfe, 0xc2}, 4, O_UD, -1},
    {"VPERMILPS with W", {0xc4, 0xe2, 0xf1, 0x0c, 0xc2}, 5, O_UD, -1},
    {"VLDMXCSR with L", {0xc5, 0xfc, 0xae, 0x13}, 4, O_UD, -1},
    {"VMOVQ with L", {0xc5, 0xfe, 0x7e, 0xc1}, 4, O_UD, -1},
    {"VMOVLPD from a register", {0xc5, 0xf1, 0x12, 0xc2}, 4, O_UD, -1},
    {"VMOVNTPS to a register", {0xc5, 0xf8, 0x2b, 0xc2}, 4, O_UD, -1},
    {"VLDDQU from a register", {0xc5, 0xfb, 0xf0, 0xc2}, 4, O_UD, -1},
    {"VPMOVMSKB from memory", {0xc5, 0xf9, 0xd7, 0x03}, 4, O_UD, -1},
    {"VPSRLD of memory", {0xc5, 0xf1, 0x72, 0x13, 0x05}, 5, O_UD, -1},
    {"map 4", {0xc4, 0xe4, 0x79, 0x58, 0xc1}, 5, O_UD, -1},
    {"VPINSRW with L", {0xc5, 0xf5, 0xc4, 0xc1, 0x00}, 5, O_UD, -1},
    {"VMOVD with L", {0xc5, 0xfd, 0x6e, 0xc1}, 4, O_UD, -1},
    {"VAESENC with L", {0xc4, 0xe2, 0x75, 0xdc, 0xc2}, 5, O_UD, -1},
    {"VPERMQ without W", {0xc4, 0xe3, 0x7d, 0x00, 0xc1, 0x1b}, 6, O_UD, -1},
    {"VPERMD without L", {0xc4, 0xe2, 0x71, 0x36, 0xc2}, 5, O_UD, -1},
    {"VPSRAVD with W", {0xc4, 0xe2, 0xf5, 0x46, 0xc2}, 5, O_UD, -1},
    {"VPBROADCASTD with W", {0xc4, 0xe2, 0xf9, 0x58, 0xc1}, 5, O_UD, -1},
    {"VBROADCASTF128 from a register", {0xc4, 0xe2, 0x7d, 0x1a, 0xc1}, 5, O_UD, -1},
    {"VEXTRACTF128 with VEX.vvvv", {0xc4, 0xe3, 0x75, 0x19, 0xd0, 0x00}, 6, O_UD, -1},
    {"VGATHERDPS without a SIB byte", {0xc4, 0xe2, 0x75, 0x92, 0x03}, 5, O_UD, -1},
    {"VFMADD231PS without 66", {0xc4, 0xe2, 0x74, 0xb8, 0xc2}, 5, O_UD, -1},
};
int main(void) {
    for (u32 k = 0; k < sizeof ok / sizeof *ok; k++)
        t(&ok[k]);
    for (u32 k = 0; k < sizeof avx / sizeof *avx; k++)
        t(&avx[k]);
    Insn i; // in 32-bit code C5 is LDS unless the next byte looks like a register form
    static const u8 lds[15] = {0xc5, 0x03}, add[15] = {0xc5, 0xf0, 0x58, 0xc2};
    if (x86_decode_mode(&i, lds, 15, 4) != 2 || i.op != O_SYS || x86_decode_mode(&i, add, 15, 4) != 4 || i.op != O_AVX)
        printf("FAIL C5 in 32-bit code\n"), bad++;
    static const u8 w1[][15] = {{0xc4, 0xe2, 0xf1, 0x0c, 0xc2}, {0xc4, 0xe2, 0xf9, 0x0e, 0xc1}, {0xc4, 0xe3, 0xf1, 0x4a, 0xc2, 0x30}};
    for (int k = 0; k < 3; k++) // W must be 0 in 32-bit code too
        if (x86_decode_mode(&i, w1[k], 15, 4) <= 0 || i.op != O_UD) printf("FAIL W1 case %d in 32-bit code\n", k), bad++;
    static const u8 v3[][15] = {{0xc4, 0xe1, 0x38, 0x58, 0xc2}, {0xc4, 0xe1, 0x38, 0x28, 0x03}}; // the top bit of VEX.vvvv in 32-bit code
    if (x86_decode_mode(&i, v3[0], 15, 4) != 5 || i.op != O_AVX || i.sub || x86_decode_mode(&i, v3[1], 15, 4) <= 0 || i.op != O_UD)
        printf("FAIL VEX.vvvv in 32-bit code\n"), bad++;
    for (int n = 1; n < 4; n++) // cut short: ask for more bytes
        if (x86_decode(&i, add, n)) printf("FAIL cut to %d bytes\n", n), bad++;
    for (u32 k = 0; k < sizeof ud / sizeof *ud; k++)
        t(&ud[k]);
    printf("VEX decode: %u BMI and legacy, %u AVX, %u #UD, %d mismatches\n", (u32)(sizeof ok / sizeof *ok),
           (u32)(sizeof avx / sizeof *avx), (u32)(sizeof ud / sizeof *ud), bad);
    return bad != 0;
}
