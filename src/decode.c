// SPDX-License-Identifier: GPL-3.0-only
// Instruction decoder: turns bytes into an Insn that the interpreter and the JIT share. mode: 8 for 64-bit code, 4 and 2
// for 32- and 16-bit code.
#include "cpu.h"
#include <string.h>

/* 0F opcodes without a ModRM byte. */
static int nomodrm0f(u8 o) {
    return (o >= 0x04 && o <= 0x0c) || o == 0x0e || (o >= 0x30 && o <= 0x37) || o == 0x77 || (o & 0xf0) == 0x80 || o == 0xa0 ||
           o == 0xa1 || o == 0xa2 || o == 0xa8 || o == 0xa9 || o == 0xaa || (o >= 0xc8 && o <= 0xcf) || o == 0xff;
}
static int is_sse(u8 o) {
    return (o >= 0x10 && o <= 0x17) || (o >= 0x28 && o <= 0x2f) || (o >= 0x50 && o <= 0x76) || (o >= 0x7c && o <= 0x7f) ||
           o == 0x77 || o == 0xc2 || (o >= 0xc4 && o <= 0xc6) || (o >= 0xd0 && o <= 0xfe);
}

#define FORM(O, D, S) (i->op = O, i->dk = D, i->sk = S)

static int dec_prefix(Insn *i, const u8 **pp, const u8 *end, int avail, int mode, int legacy, int *p66, int *sego, int *rex, u8 *o_out, int *ret) {
    const u8 *p = *pp;
    u8 o;
    for (;;) {
        if (end - p < 1) { *ret = avail >= 15 ? -1 : 0; return 1; }
        o = *p++;
        if (o == 0x66)
            *p66 = 1;
        else if (o == 0x67)
            i->asz = mode == 4 ? 2 : 4;
        else if (o == 0xf2 || o == 0xf3)
            i->rep = o;
        else if (o == 0xf0)
            i->lock = 1;
        else if (o == 0x64 || o == 0x65)
            i->seg = o - 0x60, *sego = i->seg + 1;
        else if (o == 0x2e || o == 0x36 || o == 0x3e || o == 0x26)
            *sego = (o >> 3 & 3) + 1;
        else if ((o & 0xf0) == 0x40 && !legacy) {
            *rex = o;
            if (end - p < 1) { *ret = avail >= 15 ? -1 : 0; return 1; }
            if ((*p & 0xf0) == 0x40 || *p == 0x66 || *p == 0x67 || (*p & 0xfe) == 0xf2 || *p == 0xf0 || (*p & 0xfe) == 0x64 ||
                (*p & 0xe7) == 0x26)
                *rex = 0; // a REX not directly before the opcode is ignored
            else {
                o = *p++;
                break;
            }
        } else
            break;
    }
    *pp = p;
    *o_out = o;
    return 0;
}

static int dec_modrm(Insn *i, const u8 **pp, const u8 *end, int avail, int *ret, int two, int map, u8 o, int legacy, int R, int X, int B) {
    const u8 *p = *pp;
    int mod = 0, rm = 0;
    if (end - p < 1) { *ret = avail >= 15 ? -1 : 0; return 1; }
    u8 m = *p++;
    mod = m >> 6;
    rm = m & 7;
    i->reg = (m >> 3 & 7) | R;
    i->rm = rm | B;
    if (two && !map && o >= 0x20 && o <= 0x23)
        mod = 3;
    if (mod != 3 && i->asz == 2) {
        static const s8 b16[8] = {RBX, RBX, RBP, RBP, RSI, RDI, RBP, RBX}, x16[8] = {RSI, RDI, RSI, RDI, -1, -1, -1, -1};
        int dsz = mod == 1 ? 1 : mod == 2 || rm == 6 ? 2 : 0;
        i->mem = 1;
        i->base = !mod && rm == 6 ? -1 : b16[rm];
        i->index = x16[rm];
        if (i->base == RBP)
            i->sg = 2;
        if (end - p < dsz) { *ret = avail >= 15 ? -1 : 0; return 1; }
        if (dsz == 1)
            i->disp = (s8)*p;
        else if (dsz == 2)
            i->disp = (s16)(p[0] | p[1] << 8);
        p += dsz;
    } else if (mod != 3) {
        i->mem = 1;
        int dsz = mod == 1 ? 1 : mod == 2 ? 4 : 0;
        if (rm == 4) {
            if (end - p < 1) { *ret = avail >= 15 ? -1 : 0; return 1; }
            u8 s = *p++;
            i->scale = s >> 6;
            i->index = (s >> 3 & 7) | X;
            if (i->index == 4)
                i->index = -1;
            i->base = (s & 7) | B;
            if ((s & 7) == 5 && !mod)
                i->base = -1, dsz = 4;
        } else if (rm == 5 && !mod)
            i->rip = !legacy, dsz = 4;
        else
            i->base = rm | B;
        if (end - p < dsz) { *ret = avail >= 15 ? -1 : 0; return 1; }
        if (dsz == 1)
            i->disp = (s8)*p;
        else if (dsz == 4) {
            s32 d;
            memcpy(&d, p, 4);
            i->disp = d;
        }
        p += dsz;
        if (i->base == RSP || i->base == RBP)
            i->sg = 2;
    }
    *pp = p;
    return 0;
}

static int dec_one1(Insn *i, u8 o, int legacy, int psz, int nsz, int isz, int g, int B, int *imm, const u8 **pp, const u8 *end, int avail, int osz, int *ret) {
    const u8 *p = *pp;
    switch (o) {
    case 0x00 ... 0x3f:
        if ((o & 7) > 5) {
            if (legacy)
                i->op = O_SYS, i->osz = psz; // segment pushes and pops, DAA, DAS, AAA, AAS
            break;
        }
        i->sub = o >> 3;
        if (!(o & 1))
            i->osz = 1;
        if ((o & 7) < 2)
            FORM(O_ALU, K_RM, K_REG);
        else if ((o & 7) < 4)
            FORM(O_ALU, K_REG, K_RM);
        else {
            FORM(O_ALU, K_RM, K_IMM);
            i->rm = 0;
            *imm = o & 1 ? isz : 1;
        }
        break;
    case 0x40 ... 0x4f: // legacy only: these are REX otherwise
        FORM(o < 0x48 ? O_INC : O_DEC, K_RM, K_NONE);
        i->rm = o & 7;
        break;
    case 0x60:
    case 0x61:
    case 0x62:
    case 0xc4:
    case 0xc5:
    case 0xce:
    case 0xd4:
    case 0xd5:
    case 0xd6:
        if (!legacy)
            break;
        i->op = O_SYS;
        *imm = o == 0xd4 || o == 0xd5;
        break;
    case 0x9a:
    case 0xea: // the offset in disp, the selector in imm
        if (!legacy)
            break;
        i->op = O_SYS;
        if (end - p < osz) { *ret = avail >= 15 ? -1 : 0; return 1; }
        i->disp = 0;
        memcpy(&i->disp, p, osz);
        p += osz;
        *imm = 2;
        break;
    case 0x50 ... 0x57:
        FORM(O_PUSH, K_NONE, K_RM);
        i->rm = (o & 7) | B;
        i->osz = psz;
        break;
    case 0x58 ... 0x5f:
        FORM(O_POP, K_RM, K_NONE);
        i->rm = (o & 7) | B;
        i->osz = psz;
        break;
    case 0x63:
        if (legacy) { // ARPL
            i->op = O_SYS;
            break;
        }
        FORM(O_MOVSX, K_REG, K_RM);
        i->ssz = osz == 2 ? 2 : 4;
        break;
    case 0x68:
    case 0x6a:
        FORM(O_PUSH, K_NONE, K_IMM);
        *imm = o == 0x6a ? 1 : isz;
        i->osz = psz;
        break;
    case 0x69:
    case 0x6b:
        FORM(O_IMUL, K_REG, K_IMM);
        *imm = o == 0x6b ? 1 : isz;
        break;
    case 0x70 ... 0x7f:
        i->op = O_JCC;
        i->osz = nsz;
        i->sub = o & 15;
        *imm = 1;
        break;
    case 0x80 ... 0x83:
        if (o == 0x82 && !legacy)
            break;
        FORM(O_ALU, K_RM, K_IMM);
        i->sub = g;
        if (!(o & 1))
            i->osz = 1;
        *imm = o == 0x81 ? isz : 1;
        break;
    case 0x84:
    case 0x85:
        FORM(O_TEST, K_RM, K_REG);
        if (o == 0x84)
            i->osz = 1;
        break;
    case 0x86:
    case 0x87:
        FORM(O_XCHG, K_RM, K_REG);
        if (o == 0x86)
            i->osz = 1;
        break;
    case 0x88:
    case 0x89:
        FORM(O_MOV, K_RM, K_REG);
        if (o == 0x88)
            i->osz = 1;
        break;
    case 0x8a:
    case 0x8b:
        FORM(O_MOV, K_REG, K_RM);
        if (o == 0x8a)
            i->osz = 1;
        break;
    case 0x8d:
        if (i->mem)
            FORM(O_LEA, K_REG, K_NONE);
        break;
    case 0x8f:
        if (!g)
            FORM(O_POP, K_RM, K_NONE), i->osz = psz;
        break;
    default: return -1;
    }
    *pp = p;
    return 0;
}

/* The VEX forms of AVX, AVX2, FMA and F16C. 0: not one of them (#UD), 1: VEX.vvvv must be unused, 2: it names an operand.
 * l and w are VEX.L and VEX.W; 4 is added if L is ignored, as the scalar floating-point forms do. */
static int vex_form(int map, int pp, u8 o, int l, int w, int mem, int g) {
    if (map == 1) {
        if (pp >= 2) { // scalar single and double, and a few packed forms that share their prefixes
            switch (o) {
            case 0x10: case 0x11: return 4 | (mem ? 1 : 2);
            case 0x2a: case 0x51: case 0x58 ... 0x5a: case 0x5c ... 0x5f: case 0xc2: return 4 | 2;
            case 0x52: case 0x53: return pp == 2 ? 4 | 2 : 0;
            case 0x2c: case 0x2d: return 4 | 1;
            case 0x12: case 0x70: case 0xe6: return 1;
            case 0x16: case 0x5b: case 0x6f: case 0x7f: return pp == 2;
            case 0x7e: return pp == 2 && !l;
            case 0x7c: case 0x7d: case 0xd0: return pp == 3 ? 2 : 0;
            case 0xf0: return pp == 3 && mem;
            }
            return 0;
        }
        switch (o) { // PS and PD
        case 0x2e: case 0x2f: return 4 | 1;
        case 0x77: return !pp ? 4 | 1 : 0; // VZEROUPPER, VZEROALL
        case 0x10: case 0x11: case 0x28: case 0x29: case 0x51: case 0x5a: case 0x5b: return 1;
        case 0x12: case 0x16: return !l && (!pp || mem) ? 2 : 0;
        case 0x13: case 0x17: return !l && mem;
        case 0x2b: return mem;
        case 0x50: return !mem;
        case 0x52: case 0x53: return !pp;
        case 0x14: case 0x15: case 0x54 ... 0x59: case 0x5c ... 0x5f: case 0xc2: case 0xc6: return 2;
        case 0xae: return !l && !pp && mem && (g == 2 || g == 3); // VLDMXCSR, VSTMXCSR
        }
        if (!pp) return 0;
        switch (o) {
        case 0x6f: case 0x70: case 0x7f: case 0xe6: return 1;
        case 0x6e: case 0x7e: case 0xd6: return !l;
        case 0xe7: return mem;
        case 0xc5: case 0xf7: return !l && !mem;
        case 0xd7: return !mem;
        case 0xc4: return !l ? 2 : 0;
        case 0x71: case 0x72: return !mem && (g == 2 || g == 4 || g == 6) ? 2 : 0;
        case 0x73: return !mem && (g == 2 || g == 3 || g == 6 || g == 7) ? 2 : 0;
        case 0x60 ... 0x6d: case 0x74 ... 0x76: case 0x7c: case 0x7d: case 0xd0 ... 0xd5: case 0xd8 ... 0xe5:
        case 0xe8 ... 0xef: case 0xf1 ... 0xf6: case 0xf8 ... 0xfe: return 2;
        }
        return 0;
    }
    if (pp != 1) return 0;
    if (map == 2)
        switch (o) {
        case 0x00 ... 0x0b: case 0x28: case 0x29: case 0x2b: case 0x37 ... 0x40: return 2;
        case 0xdc ... 0xdf: return !l ? 2 : 0;               // AES
        case 0x0c: case 0x0d: return w ? 0 : 2;              // VPERMILPS, VPERMILPD
        case 0x2c ... 0x2f: return w || !mem ? 0 : 2;        // VMASKMOVPS, VMASKMOVPD
        case 0x0e: case 0x0f: return !w;                     // VTESTPS, VTESTPD
        case 0x13: case 0x18: case 0x58: case 0x59: case 0x78: case 0x79: return !w; // VCVTPH2PS, broadcasts of 4, 4, 8, 1 and 2 bytes
        case 0x19: return !w && l;                           // VBROADCASTSD
        case 0x1a: case 0x5a: return !w && l && mem;         // VBROADCASTF128, VBROADCASTI128
        case 0x16: case 0x36: return !w && l ? 2 : 0;        // VPERMPS, VPERMD
        case 0x46: return w ? 0 : 2;                         // VPSRAVD
        case 0x45: case 0x47: return 2;                      // VPSRLV, VPSLLV
        case 0x8c: case 0x8e: case 0x90 ... 0x93: return mem ? 2 : 0; // VPMASKMOV, gathers
        case 0x96 ... 0x9f: case 0xa6 ... 0xaf: case 0xb6 ... 0xbf: return (o & 15) >= 9 && o & 1 ? 4 | 2 : 2; // FMA
        case 0x2a: return mem;
        case 0x17: case 0x1c ... 0x1e: case 0x20 ... 0x25: case 0x30 ... 0x35: return 1;
        case 0x41: case 0xdb: return !l;
        }
    else
        switch (o) {
        case 0x00: case 0x01: return w && l;                 // VPERMQ, VPERMPD
        case 0x02: return w ? 0 : 2;                         // VPBLENDD
        case 0x04: case 0x05: case 0x1d: return !w;          // VPERMILPS, VPERMILPD, VCVTPS2PH
        case 0x06: case 0x18: case 0x38: case 0x46: return !w && l ? 2 : 0; // VPERM2F128, VINSERTF128, VINSERTI128, VPERM2I128
        case 0x19: case 0x39: return !w && l;                // VEXTRACTF128, VEXTRACTI128
        case 0x0a: case 0x0b: return 4 | 2;
        case 0x08: case 0x09: return 1;
        case 0x14 ... 0x17: case 0x60 ... 0x63: case 0xdf: return !l;
        case 0x0c ... 0x0f: case 0x40: case 0x42: return 2;
        case 0x20 ... 0x22: case 0x41: case 0x44: return !l ? 2 : 0;
        case 0x4a ... 0x4c: return w ? 0 : 2; // VBLENDVPS, VBLENDVPD, VPBLENDVB
        }
    return 0;
}

static void dec_two(Insn *i, u8 o, int map, int vex, int vl, int vw, int vn, int g, int bsz, int nsz, int p66, int B, int *imm) {
    if (vex) {
        int pp = i->ssz;
        if (vl || map == 1 ? 0 : map == 3 ? o == 0xf0 && pp == 3 && vn :
            (!pp && (o == 0xf2 || (o == 0xf3 && g >= 1 && g <= 3))) ||
            (o == 0xf5 && pp != 1) || (o == 0xf6 && pp == 3) || o == 0xf7) {
            i->op = O_SSE;
            i->opc = 0x1000 | pp << 8 | o;
            *imm = map == 3;
        } else {
            int f = vex_form(map, pp, o, vl, vw, i->mem, i->reg & 7);
            int lig = f & 4;
            f &= 3;
            if (map == 2 && o >= 0x90 && o <= 0x93) { // the index is a vector register, in a SIB byte
                if ((i->rm & 7) != 4 || i->asz == 2)
                    f = 0;
                else if (i->index < 0)
                    i->index = 4;
            }
            if (f == 2 || (f && vn)) {
                i->op = O_AVX;
                i->vex = (vl && !lig) | vw << 1;
                i->opc = (map == 1 ? pp << 8 : map == 2 ? 0x500 : 0x900) | o;
                i->ssz = f == 2;
                if (o == 0x77 && map == 1)
                    i->imm = vl;
            }
            *imm = map == 3 || (map == 1 && ((o >= 0x70 && o <= 0x73) || o == 0xc2 || (o >= 0xc4 && o <= 0xc6)));
        }
    } else if (map == 2 && (o & ~1) == 0xf0) {
        if (i->rep == 0xf2 || (!i->rep && i->mem))
            i->op = O_SSE, i->opc = (i->rep ? 0xdf0 : 0xcf0) | (o & 1);
    } else if (map == 2 && o == 0x82 && p66 && !i->rep && i->mem) { // INVPCID
        i->op = O_SYS, i->opc = 0x382;
    } else if (map) {
        int ss = map == 2 ? o <= 0x0b || (o >= 0x1c && o <= 0x1e) : o == 0x0f;
        int sha = map == 2 ? (o >= 0xc8 && o <= 0xcd) : o == 0xcc;
        int ok = map == 2 ? o == 0x10 || o == 0x14 || o == 0x15 || o == 0x17 ||
            (o >= 0x20 && o <= 0x25) || o == 0x28 || o == 0x29 || (o == 0x2a && i->mem) || o == 0x2b ||
            (o >= 0x30 && o <= 0x35) || (o >= 0x37 && o <= 0x41) || (o >= 0xdb && o <= 0xdf) :
            (o >= 8 && o <= 0x0e) || (o >= 0x14 && o <= 0x17) || (o >= 0x20 && o <= 0x22) ||
            (o >= 0x40 && o <= 0x42) || o == 0x44 || (o >= 0x60 && o <= 0x63) || o == 0xdf;
        if (!i->rep && (ss || (p66 && ok) || (!p66 && sha)))
            i->op = O_SSE, i->opc = (map == 2 ? 0x400 : 0x800) | p66 << 8 | o;
        *imm = map == 3;
    } else if (i->rep == 0xf3 && (o == 0xb8 || o == 0xbc || o == 0xbd))
        i->op = O_SSE, i->opc = 0xc00 | o;
    else if (is_sse(o)) {
        i->op = O_SSE;
        int px = i->rep == 0xf3 ? 2 : i->rep == 0xf2 ? 3 : p66;
        i->opc = px << 8 | o;
        if ((o >= 0x70 && o <= 0x73) || o == 0xc2 || (o >= 0xc4 && o <= 0xc6))
            *imm = 1;
    } else
        switch (o) {
        case 0x01:
            if (!i->mem && g == 2 && (p66 || i->rep)) // XGETBV and XSETBV take no prefix
                break;
            /* fallthrough */
        case 0x05:
        case 0x07:
        case 0x00:
        case 0x02:
        case 0x03:
        case 0x06:
        case 0x08:
        case 0x09:
        case 0x20 ... 0x23:
        case 0x30 ... 0x35:
        case 0xa0 ... 0xa2:
        case 0xa8 ... 0xa9:
        case 0xb2:
        case 0xb4:
        case 0xb5:
            i->op = O_SYS;
            break;
        case 0x0d:
        case 0x18 ... 0x1f:
            i->op = O_NOP;
            break;
        case 0x40 ... 0x4f:
            FORM(O_CMOV, K_REG, K_RM);
            i->sub = o & 15;
            break;
        case 0x80 ... 0x8f:
            i->op = O_JCC;
            i->osz = nsz;
            i->sub = o & 15;
            *imm = bsz;
            break;
        case 0x90 ... 0x9f:
            FORM(O_SETCC, K_RM, K_NONE);
            i->sub = o & 15;
            i->osz = 1;
            break;
        case 0xa3:
        case 0xab:
        case 0xb3:
        case 0xbb:
            FORM(O_BT, K_RM, K_REG);
            i->sub = o >> 3 & 3;
            break;
        case 0xba:
            if (g < 4)
                break;
            FORM(O_BT, K_RM, K_IMM);
            i->sub = g & 3;
            *imm = 1;
            break;
        case 0xa4:
        case 0xa5:
        case 0xac:
        case 0xad:
            FORM(o < 0xa8 ? O_SHLD : O_SHRD, K_RM, o & 1 ? K_CL : K_IMM);
            *imm = !(o & 1);
            break;
        case 0xae:
            if (i->mem && g >= 4 && g <= 6 && (p66 || i->rep)) // XSAVE, XRSTOR and XSAVEOPT take no prefix
                break;
            if (i->mem || g < 4)
                i->op = O_SYS;
            else
                i->op = O_NOP, i->sub = 1; // fences
            break;
        case 0xaf:
            FORM(O_IMUL, K_REG, K_RM);
            break;
        case 0xb0:
        case 0xb1:
            FORM(O_CMPXCHG, K_RM, K_REG);
            if (o == 0xb0)
                i->osz = 1;
            break;
        case 0xb6:
        case 0xb7:
        case 0xbe:
        case 0xbf:
            FORM(o < 0xb8 ? O_MOVZX : O_MOVSX, K_REG, K_RM);
            i->ssz = o & 1 ? 2 : 1;
            break;
        case 0xbc:
        case 0xbd:
            FORM(o == 0xbc ? O_BSF : O_BSR, K_REG, K_RM);
            break;
        case 0xc0:
        case 0xc1:
            FORM(O_XADD, K_RM, K_REG);
            if (o == 0xc0)
                i->osz = 1;
            break;
        case 0xc3:
            if (i->mem)
                FORM(O_MOV, K_RM, K_REG);
            break;
        case 0xc7:
            if (g == 1 && i->mem)
                i->op = O_CMPXCHG16B;
            break;
        case 0xc8 ... 0xcf:
            FORM(O_BSWAP, K_RM, K_NONE);
            i->rm = (o & 7) | B;
            break;
        }
}

static int dec_tail(Insn *i, const u8 **pp, const u8 *end, int avail, const u8 *p0, int imm) {
    const u8 *p = *pp;
    if (imm) {
        if (end - p < imm) return avail >= 15 ? -1 : 0;
        s64 v = 0;
        memcpy(&v, p, imm);
        p += imm;
        i->imm = imm == 1 ? (s8)v : imm == 2 ? (s16)v : imm == 4 ? (s32)v : v;
        if (i->op == O_SHIFT || i->op == O_SHLD || i->op == O_SHRD || i->op == O_SSE || i->op == O_AVX || i->op == O_RET || i->opc == 0x9a || i->opc == 0xea)
            i->imm = imm == 1 ? (u8)v : (u16)v;
    }
    i->len = p - p0;
    if (i->len > 15)
        return -1;
    if (i->lock && !(i->mem && i->dk == K_RM &&
                     ((i->op == O_ALU && i->sub != CMP) || i->op == O_INC || i->op == O_DEC || i->op == O_NOT || i->op == O_NEG ||
                      i->op == O_XCHG || i->op == O_XADD || i->op == O_CMPXCHG || (i->op == O_BT && i->sub))) &&
        i->op != O_CMPXCHG16B)
        i->op = O_UD;
    return i->len;
}

int x86_decode_mode(Insn *i, const u8 *p0, int avail, int mode) {
    const u8 *p = p0, *end = p0 + avail;
#define NEED(n)                                                                                                        \
    do {                                                                                                               \
        if (end - p < (n))                                                                                             \
            return avail >= 15 ? -1 : 0;                                                                               \
    } while (0)
    memset(i, 0, sizeof *i);
    i->base = i->index = -1;
    i->asz = mode;
    int legacy = mode != 8, sego = 0, p66 = 0, rex = 0, imm = 0;
    u8 o;
    int ret;
    if (dec_prefix(i, &p, end, avail, mode, legacy, &p66, &sego, &rex, &o, &ret))
        return ret;
    // SSE opc bases: 400/800 for 0F38/0F3A, c00 for scalar, 1000 for BMI (sub = VEX.vvvv).
    int map = 0, vex = 0, vl = 0, vw = 0, vn = 0;
    if (o == 0xc4 || o == 0xc5) {
        NEED(1);
        if (!legacy || *p >= 0xc0) { // otherwise LES or LDS
            int two = o == 0xc5;
            NEED(two ? 2 : 3);
            int a = *p++, b = two ? a & 0x7f : *p++; // the short form: R in bit 7; X, B and W are 0 and the map is 0F
            map = two ? 1 : a & 31;
            if (rex || p66 || i->rep || map < 1 || map > 3) {
                i->len = p + 1 - p0;
                return i->len > 15 ? -1 : i->len;
            }
            vex = 1;
            rex = 0x40 | (legacy ? 0 : two ? ~a >> 5 & 4 : (~a >> 5 & 7) | (b >> 4 & 8));
            i->sub = ~b >> 3 & (legacy ? 7 : 15);
            i->ssz = b & 3;
            vl = b >> 2 & 1;
            vn = (b & 0x78) == 0x78; // VEX.vvvv unused: all four bits, though 32-bit code ignores the top one of an operand
            vw = !two && b >> 7; // 32-bit code has no 64-bit operands, but W still tells valid encodings from others
            o = *p++;
        }
    }
    i->rex = rex;
    int W = rex >> 3 & 1, R = (rex & 4) << 1, X = (rex & 2) << 2, B = (rex & 1) << 3, two = 0;
    int osz = W ? 8 : p66 != (mode == 2) ? 2 : 4, has = 0;
    if (vex) two = 1, has = map != 1 || o != 0x77, osz = W ? 8 : 4;
    else if (o == 0x0f) {
        NEED(1);
        two = 1;
        o = *p++;
        has = !nomodrm0f(o);
        if (o == 0x38 || o == 0x3a) {
            NEED(1);
            map = o == 0x38 ? 2 : 3;
            o = *p++;
        }
    } else
        has = (o < 0x40 && (o & 7) < 4) || o == 0x63 || o == 0x69 || o == 0x6b || (o >= 0x80 && o <= 0x8f) || (o & 0xfe) == 0xc0 ||
              (o & 0xfc) == 0xd0 || (o >= 0xd8 && o <= 0xdf) || (o & 0xfe) == 0xc6 || (legacy && (o == 0x62 || (o & 0xfe) == 0xc4)) || (o & 0xfe) == 0xf6 || (o & 0xfe) == 0xfe;
    i->opc = two << 8 | o;
    i->osz = osz;
    int psz = legacy ? osz : osz == 2 ? 2 : 8, nsz = legacy ? osz : 8, bsz = legacy ? osz : 4; // pushes, near branches, their displacement
    i->sg = 3;
    int isz = osz == 8 ? 4 : osz; // immediate of an operand-sized instruction
    if (has && dec_modrm(i, &p, end, avail, &ret, two, map, o, legacy, R, X, B))
        return ret;
    if (sego)
        i->sg = sego - 1;
    int g = i->reg & 7;
    if (!two) {
        int hr = dec_one1(i, o, legacy, psz, nsz, isz, g, B, &imm, &p, end, avail, osz, &ret);
        if (hr > 0)
            return ret;
    }
    if (!two)
        switch (o) {
        case 0x90 ... 0x97:
            if (o == 0x90 && !B) {
                i->op = O_NOP;
                break;
            }
            FORM(O_XCHG, K_RM, K_REG);
            i->rm = (o & 7) | B;
            i->reg = 0;
            break;
        case 0x98:
            i->op = O_CBW;
            break;
        case 0x99:
            i->op = O_CWD;
            break;
        case 0x9b:
            i->op = O_SYS; // WAIT/FWAIT
            break;
        case 0x9c:
            i->op = O_PUSHF;
            i->osz = psz;
            break;
        case 0x9d:
            i->op = O_POPF;
            i->osz = psz;
            break;
        case 0x9e:
            i->op = O_SAHF;
            break;
        case 0x9f:
            i->op = O_LAHF;
            break;
        case 0xa0 ... 0xa3: {
            int n = i->asz;
            NEED(n);
            i->disp = 0;
            memcpy(&i->disp, p, n);
            p += n;
            i->mem = 1;
            if (!(o & 1))
                i->osz = 1;
            if (o < 0xa2)
                FORM(O_MOV, K_REG, K_RM);
            else
                FORM(O_MOV, K_RM, K_REG);
            break;
        }
        case 0xa4:
        case 0xa5:
            i->op = O_MOVS;
            goto str;
        case 0xa6:
        case 0xa7:
            i->op = O_CMPS;
            goto str;
        case 0xaa:
        case 0xab:
            i->op = O_STOS;
            goto str;
        case 0xac:
        case 0xad:
            i->op = O_LODS;
            goto str;
        case 0xae:
        case 0xaf:
            i->op = O_SCAS;
        str:
            if (!(o & 1))
                i->osz = 1;
            break;
        case 0xa8:
        case 0xa9:
            FORM(O_TEST, K_RM, K_IMM);
            i->rm = 0;
            imm = o & 1 ? isz : 1;
            if (o == 0xa8)
                i->osz = 1;
            break;
        case 0xb0 ... 0xb7:
            FORM(O_MOV, K_RM, K_IMM);
            i->rm = (o & 7) | B;
            i->osz = 1;
            imm = 1;
            break;
        case 0xb8 ... 0xbf:
            FORM(O_MOV, K_RM, K_IMM);
            i->rm = (o & 7) | B;
            imm = osz;
            break;
        case 0xc0:
        case 0xc1:
        case 0xd0 ... 0xd3:
            FORM(O_SHIFT, K_RM, o >= 0xd2 ? K_CL : K_IMM);
            i->sub = g;
            if (!(o & 1))
                i->osz = 1;
            if (o < 0xd0)
                imm = 1;
            else
                i->imm = 1;
            break;
        case 0xc2:
            i->op = O_RET;
            i->osz = nsz;
            imm = 2;
            break;
        case 0xc3:
            i->op = O_RET;
            i->osz = nsz;
            break;
        case 0xc6:
        case 0xc7:
            if (g)
                break;
            FORM(O_MOV, K_RM, K_IMM);
            if (o == 0xc6)
                i->osz = 1;
            imm = o == 0xc6 ? 1 : isz;
            break;
        case 0xc9:
            i->op = O_LEAVE;
            i->osz = psz;
            break;
        case 0xcd:
        case 0xe4 ... 0xe7:
            i->op = O_SYS;
            imm = 1;
            break;
        case 0xcc:
        case 0xcf:
        case 0xec ... 0xef:
        case 0xf4:
        case 0xfa:
        case 0xfb:
        case 0x6c ... 0x6f:
        case 0xca ... 0xcb:
        case 0x8c:
        case 0x8e:
        case 0xc8:
        case 0xd7:
            i->op = O_SYS;
            if (o == 0xca)
                imm = 2;
            if (o == 0xc8)
                imm = 3, i->osz = psz;
            break;
        case 0xd8 ... 0xdf:
            i->op = O_X87;
            break;
        case 0xe0 ... 0xe3:
            i->op = O_LOOP;
            i->osz = nsz;
            i->sub = o & 3;
            imm = 1;
            break;
        case 0xe8:
            i->op = O_CALL;
            i->osz = nsz;
            imm = bsz;
            break;
        case 0xe9:
        case 0xeb:
            i->op = O_JMP;
            i->osz = nsz;
            imm = o == 0xe9 ? bsz : 1;
            break;
        case 0xf5:
            i->op = O_CMC;
            break;
        case 0xf6:
        case 0xf7:
            if (o == 0xf6)
                i->osz = 1;
            i->dk = i->sk = K_RM;
            if (g < 2) {
                FORM(O_TEST, K_RM, K_IMM);
                imm = o == 0xf6 ? 1 : isz;
            } else
                i->op = (const u8[]){0, 0, O_NOT, O_NEG, O_MUL, O_IMUL1, O_DIV, O_IDIV}[g];
            break;
        case 0xf8:
            i->op = O_CLC;
            break;
        case 0xf9:
            i->op = O_STC;
            break;
        case 0xfc:
            i->op = O_CLD;
            break;
        case 0xfd:
            i->op = O_STD;
            break;
        case 0xfe:
        case 0xff:
            if (o == 0xfe)
                i->osz = 1;
            if (g < 2)
                FORM(g ? O_DEC : O_INC, K_RM, K_NONE);
            else if (o == 0xfe)
                break;
            else if (g == 2 || g == 4)
                FORM(g == 2 ? O_CALLI : O_JMPI, K_NONE, K_RM), i->osz = nsz;
            else if (g == 6)
                FORM(O_PUSH, K_NONE, K_RM), i->osz = psz;
            else if (g != 7)
                i->op = O_SYS;
            break;
        }
    else
        dec_two(i, o, map, vex, vl, vw, vn, g, bsz, nsz, p66, B, &imm);
    return dec_tail(i, &p, end, avail, p0, imm);

}
int x86_decode(Insn *i, const u8 *p, int avail) { return x86_decode_mode(i, p, avail, 8); }
