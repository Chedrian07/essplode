// SPDX-License-Identifier: GPL-3.0-only
// Deterministic edge values for the flag-setting integer instructions. Set ed_hook and call edge_all().
#pragma once
#include <stdint.h>
#include <string.h>
static u8 ed_pat[4096];
static void (*ed_hook)(const char *nm, int osz, int cnt, const u8 *code, int len, const u64 *r, u64 fl, u32 flmask);
static void ed_case(const char *nm, int osz, int cnt, const u8 *code, int len, const u64 *r, u64 fl, u32 flmask) {
    if (ed_hook)
        ed_hook(nm, osz, cnt, code, len, r, fl, flmask);
}
static int ed_pfx(u8 *b, int osz, int f3) {
    int n = 0;
    if (osz == 2)
        b[n++] = 0x66;
    if (f3)
        b[n++] = 0xf3;
    if (osz == 8)
        b[n++] = 0x48;
    return n;
}
static int ed_vals(int osz, u64 *v) {
    static const u64 c[] = {0, 1, 2, 3, 0xf, 0x10, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000,
                            0xffffffff, 1ull << 32, 0x7fffffffffffffffull, 0x8000000000000000ull, 0xfffffffffffffffeull,
                            0xffffffffffffffffull, 0xaaaaaaaaaaaaaaaaull, 0x5555555555555555ull};
    u64 m = osz == 8 ? ~0ull : (1ull << (osz * 8)) - 1;
    int n = 0;
    for (unsigned i = 0; i < sizeof c / sizeof *c; i++) {
        u64 x = c[i] & m;
        int dup = 0;
        for (int j = 0; j < n; j++)
            if (v[j] == x)
                dup = 1;
        if (!dup && n < 24)
            v[n++] = x;
    }
    return n;
}
static u64 ed_regval(int osz, u64 x) {
    u64 m = osz == 8 ? ~0ull : (1ull << (osz * 8)) - 1;
    return (x & m) | (osz < 8 ? 0xdead0000cafe0000ull & ~m : 0);
}
static void ed_alu(void) {
    static const int ops[] = {ADC, SBB};
    static const u64 fls[] = {CF, 0, CF | PF | AF | SF | OF | ZF, PF | AF | SF | ZF};
    for (int op = 0; op < 2; op++) {
        int sub = ops[op];
        for (int osz = 1; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int dir = 0; dir < 2; dir++) {
                for (int i = 0; i < nv; i++)
                    for (int j = 0; j < nv; j++) {
                        for (int f = 0; f < 4; f++) {
                            u8 code[8];
                            int l = ed_pfx(code, osz, 0);
                            code[l++] = sub * 8 + (osz == 1 ? (dir ? 2 : 0) : (dir ? 3 : 1));
                            code[l++] = dir ? 0xc0 | 0 << 3 | 1 : 0xc8;
                            u64 r[16] = {0};
                            r[RAX] = ed_regval(osz, v[i]), r[RCX] = ed_regval(osz, v[j]);
                            ed_case(dir ? "ALU r,rm" : "ALU rm,r", osz, 0, code, l, r, fls[f], STATUS);
                        }
                    }
            }
            for (int i = 0; i < nv; i++)
                for (int j = 0; j < nv; j++) {
                    for (int kind = 0; kind < 3; kind++) {
                        u8 code[12];
                        int l = ed_pfx(code, osz, 0);
                        int ilen = 0;
                        if (kind == 0) {
                            code[l++] = osz == 1 ? 0x80 : 0x81;
                            code[l++] = 0xc0 | sub << 3 | 0;
                            ilen = osz == 1 ? 1 : osz == 2 ? 2 : 4;
                        } else if (kind == 1) {
                            code[l++] = 0x83;
                            code[l++] = 0xc0 | sub << 3 | 0;
                            ilen = 1;
                        } else {
                            code[l++] = sub * 8 + (osz == 1 ? 4 : 5);
                            ilen = osz == 1 ? 1 : osz == 2 ? 2 : 4;
                        }
                        memcpy(code + l, &v[j], ilen);
                        l += ilen;
                        u64 r[16] = {0};
                        r[RAX] = ed_regval(osz, v[i]), r[RCX] = 0x123456789abcdef0ull;
                        ed_case(kind == 2 ? "ALU acc,imm" : "ALU rm,imm", osz, ilen, code, l, r, fls[(i + j) & 3], STATUS);
                    }
                }
            // Memory operands: [RBX] in page 4.
            for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                for (int j = 0; j < nv; j += (nv > 12 ? 2 : 1)) {
                    for (int dir = 0; dir < 2; dir++) {
                        u8 code[12];
                        int l = ed_pfx(code, osz, 0);
                        code[l++] = sub * 8 + (osz == 1 ? (dir ? 2 : 0) : (dir ? 3 : 1));
                        code[l++] = dir ? 0x03 : 0x0b; // dir: REG=RAX, RM=RBX; else REG=RCX, RM=RBX
                        memset(ed_pat + 0x800, 0, 8);
                        memcpy(ed_pat + 0x800, dir ? &v[j] : &v[i], osz);
                        u64 r[16] = {0};
                        r[RAX] = ed_regval(osz, v[i]), r[RCX] = ed_regval(osz, v[j]);
                        r[RBX] = DATA_VA + 0x4800;
                        ed_case(dir ? "ALUM r,m" : "ALUM m,r", osz, 0, code, l, r, (i + j & 1 ? CF : 0) | PF | AF | SF | OF | ZF, STATUS);
                    }
                }
            }
        }
    }
}
static void ed_rot(void) {
    static const u8 cnts[][16] = {
        {0, 1, 2, 3, 7, 8, 9, 10, 16, 17, 18, 31, 32, 33, 63, 255},
        {0, 1, 2, 3, 7, 8, 9, 15, 16, 17, 18, 31, 32, 33, 63, 255},
        {0, 1, 2, 3, 7, 15, 16, 31, 32, 33, 63, 64, 255, 0, 0, 0},
        {0, 1, 2, 3, 7, 31, 32, 63, 64, 65, 127, 128, 129, 255, 0, 0}};
    static const int nc[] = {16, 16, 13, 14};
    for (int sub = 2; sub <= 3; sub++)
        for (int osz = 1; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            int wi = osz == 1 ? 0 : osz == 2 ? 1 : osz == 4 ? 2 : 3;
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int ci = 0; ci < nc[wi]; ci++) {
                int cnt = cnts[wi][ci];
                for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                    for (int cl = 0; cl < 2; cl++) {
                        u8 code[8];
                        int l = ed_pfx(code, osz, 0);
                        if (cl) {
                            code[l++] = osz == 1 ? 0xd2 : 0xd3;
                            code[l++] = 0xc0 | sub << 3 | 0;
                        } else {
                            code[l++] = osz == 1 ? 0xc0 : 0xc1;
                            code[l++] = 0xc0 | sub << 3 | 0;
                            code[l++] = cnt;
                        }
                        u64 r[16] = {0};
                        r[RAX] = ed_regval(osz, v[i]);
                        r[RCX] = (u64)(u8)cnt | 0xabcdef0000000000ull;
                        u64 fl = (cnt & 1 ? CF : 0) | PF | AF | SF | OF | ZF;
                        u32 mask = STATUS;
                        if ((cnt & (osz == 8 ? 63 : 31)) != 1)
                            mask &= ~OF;
                        ed_case(cl ? "ROT cl" : "ROT imm", osz, cnt, code, l, r, fl, mask);
                    }
                }
            }
            // Memory rotate by CL (RBX = destination).
            for (int ci = 0; ci < nc[wi]; ci++) {
                int cnt = cnts[wi][ci];
                for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                    u8 code[8];
                    int l = ed_pfx(code, osz, 0);
                    code[l++] = osz == 1 ? 0xd2 : 0xd3;
                    code[l++] = (sub << 3) | 3; // ModRM mod=00, /2 or /3, RM=RBX
                    memset(ed_pat + 0x800, 0, 8);
                    memcpy(ed_pat + 0x800, &v[i], osz);
                    u64 r[16] = {0};
                    r[RBX] = DATA_VA + 0x4800;
                    r[RCX] = (u64)(u8)cnt | 0xabcdef0000000000ull;
                    u32 mask = STATUS;
                    if ((cnt & (osz == 8 ? 63 : 31)) != 1)
                        mask &= ~OF;
                    ed_case("ROTM cl", osz, cnt, code, l, r, (cnt & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                }
            }
        }
}
static void ed_shxd(void) {
    static const u8 cnts[][12] = {
        {0, 1, 2, 3, 7, 14, 15, 16, 0, 0, 0, 0},
        {0, 1, 2, 3, 15, 16, 30, 31, 32, 33, 63, 255},
        {0, 1, 2, 3, 31, 32, 62, 63, 64, 65, 127, 255}};
    static const int nc[] = {8, 12, 12};
    for (int left = 1; left >= 0; left--)
        for (int osz = 2; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            int wi = osz == 2 ? 0 : osz == 4 ? 1 : 2;
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int ci = 0; ci < nc[wi]; ci++) {
                int cnt = cnts[wi][ci];
                if (osz == 2 && cnt > 16)
                    continue;
                for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                    for (int j = 0; j < nv; j += (nv > 12 ? 2 : 1)) {
                        for (int cl = 0; cl < 2; cl++) {
                            u8 code[8];
                            int l = ed_pfx(code, osz, 0);
                            code[l++] = 0x0f;
                            code[l++] = (left ? 0xa4 : 0xac) + cl;
                            code[l++] = 0xd0; // REG=RDX (source), RM=RAX (destination)
                            if (!cl)
                                code[l++] = cnt;
                            u64 r[16] = {0};
                            r[RAX] = ed_regval(osz, v[i]), r[RDX] = ed_regval(osz, v[j]);
                            r[RCX] = cl ? ((u64)(u8)cnt | 0x1234567800000000ull) : 0x9876543210abcdefull;
                            u32 mask = STATUS;
                            int k = cnt & (osz == 8 ? 63 : 31);
                            if (k) {
                                mask &= ~AF;
                                if (k != 1)
                                    mask &= ~OF;
                            }
                            ed_case(left ? (cl ? "SHLD cl" : "SHLD imm") : (cl ? "SHRD cl" : "SHRD imm"),
                                    osz, cnt, code, l, r, (cnt & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                        }
                    }
                }
            }
            // Memory destination [RBX], source RDX.
            for (int ci = 0; ci < nc[wi]; ci++) {
                int cnt = cnts[wi][ci];
                if (osz == 2 && cnt > 16)
                    continue;
                for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                    for (int j = 0; j < nv; j += (nv > 12 ? 2 : 1)) {
                        for (int cl = 0; cl < 2; cl++) {
                            u8 code[8];
                            int l = ed_pfx(code, osz, 0);
                            code[l++] = 0x0f;
                            code[l++] = (left ? 0xa4 : 0xac) + cl;
                            code[l++] = 0x13; // mod=00, REG=RDX, RM=RBX
                            if (!cl)
                                code[l++] = cnt;
                            memset(ed_pat + 0x800, 0, 8);
                            memcpy(ed_pat + 0x800, &v[i], osz);
                            u64 r[16] = {0};
                            r[RDX] = ed_regval(osz, v[j]), r[RBX] = DATA_VA + 0x4800;
                            r[RCX] = cl ? ((u64)(u8)cnt | 0x1234567800000000ull) : 0x9876543210abcdefull;
                            u32 mask = STATUS;
                            int k = cnt & (osz == 8 ? 63 : 31);
                            if (k) {
                                mask &= ~AF;
                                if (k != 1)
                                    mask &= ~OF;
                            }
                            ed_case(left ? (cl ? "SHLDM cl" : "SHLDM imm") : (cl ? "SHRDM cl" : "SHRDM imm"),
                                    osz, cnt, code, l, r, (cnt & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                        }
                    }
                }
            }
        }
}
static void ed_bt(void) {
    static const int idxs[] = {0, 1, 2, 7, 8, 14, 15, 16, 17, 30, 31, 32, 33, 63, 64, 65, 127, -1, -2, -8, -16, -17, -32, -33};
    static const int immc[] = {0, 1, 2, 7, 8, 14, 15, 16, 17, 31, 32, 63, 64, 127, 128, 255};
    for (int sub = 0; sub < 4; sub++)
        for (int osz = 2; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            int bits = osz * 8;
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int i = 0; i < nv; i += (nv > 12 ? 2 : 1)) {
                for (int j = 0; j < (int)(sizeof idxs / sizeof *idxs); j++) {
                    if (osz < 8 && (idxs[j] >= (1 << (bits - 1)) || idxs[j] < -(1 << (bits - 1))))
                        continue;
                    u64 idx = (u64)(s64)idxs[j] & (osz == 8 ? ~0ull : (1ull << bits) - 1);
                    for (int t = 0; t < 2; t++) {
                        u8 code[12];
                        int l = ed_pfx(code, osz, 0);
                        code[l++] = 0x0f;
                        if (!t) {
                            static const u8 opc[4] = {0xa3, 0xab, 0xb3, 0xbb};
                            code[l++] = opc[sub];
                            code[l++] = 0xc8; // REG=RCX (index), RM=RAX
                        } else {
                            code[l++] = 0xba;
                            code[l++] = 0xc0 | (4 + sub) << 3 | 0;
                            code[l++] = (u8)idxs[j];
                        }
                        u64 r[16] = {0};
                        r[RAX] = ed_regval(osz, v[i]);
                        r[RCX] = t ? 0x2222222233333333ull : ed_regval(osz, idx);
                        u32 mask = STATUS & ~(OF | SF | AF | PF);
                        ed_case(t ? "BT imm" : "BT reg", osz, t ? idxs[j] : (int)idxs[j], code, l, r,
                                (i & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                    }
                }
                // Memory forms: [RBX] points into page 4.
                for (int t = 0; t < 2; t++) {
                    static const int midx[] = {0, 1, 15, 16, 31, 32, -1, -16, -17};
                    int nm = t ? (int)(sizeof immc / sizeof *immc) : (int)(sizeof midx / sizeof *midx);
                    for (int mi = 0; mi < nm; mi++) {
                        int iv = t ? immc[mi] : midx[mi];
                        if (!t && osz < 8 && (iv >= (1 << (bits - 1)) || iv < -(1 << (bits - 1))))
                            continue;
                        u8 code[12];
                        int l = ed_pfx(code, osz, 0);
                        code[l++] = 0x0f;
                        if (!t) {
                            static const u8 opc[4] = {0xa3, 0xab, 0xb3, 0xbb};
                            code[l++] = opc[sub];
                            code[l++] = 0x08 | 3; // mod=00, reg=RCX, rm=RBX
                        } else {
                            code[l++] = 0xba;
                            code[l++] = (4 + sub) << 3 | 3; // mod=00, reg=/4+sub, rm=RBX
                            code[l++] = (u8)iv;
                        }
                        u64 r[16] = {0};
                        r[RAX] = ed_regval(osz, v[i]);
                        r[RBX] = DATA_VA + 0x4800;
                        u64 msk = osz == 8 ? ~0ull : (1ull << bits) - 1;
                        r[RCX] = t ? 0x2222222233333333ull : ((u64)(s64)iv & msk) | (0x3333000000000000ull & ~msk);
                        u32 mask = STATUS & ~(OF | SF | AF | PF);
                        ed_case(t ? "BTm imm" : "BTm reg", osz, iv, code, l, r,
                                (i & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                    }
                }
            }
        }
}
static void ed_scan(void) {
    for (int op = 0; op < 2; op++)
        for (int osz = 2; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int i = 0; i < nv; i++)
                for (int mem = 0; mem < 2; mem++) {
                    u8 code[8];
                    int l = ed_pfx(code, osz, 0);
                    code[l++] = 0x0f;
                    code[l++] = op ? 0xbd : 0xbc;
                    code[l++] = mem ? 0x03 : 0xc1;
                    u64 r[16] = {0};
                    r[RAX] = ed_regval(osz, v[(i + 3) % nv]);
                    r[RCX] = ed_regval(osz, v[i]);
                    r[RBX] = DATA_VA + 0x4800;
                    if (mem) {
                        u8 sv[8] = {0};
                        memcpy(sv, &v[i], osz);
                        memcpy(ed_pat + 0x800, sv, osz);
                    }
                    u32 mask = ZF;
                    ed_case(mem ? (op ? "BSRm" : "BSFm") : (op ? "BSR" : "BSF"), osz, mem, code, l, r,
                            (i & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                }
        }
}
static void ed_bitcnt(void) {
    for (int op = 0; op < 3; op++) {
        int opc = op == 0 ? 0xb8 : op == 1 ? 0xbc : 0xbd;
        const char *nm = op == 0 ? "POPCNT" : op == 1 ? "TZCNT" : "LZCNT";
        for (int osz = 2; osz <= 8; osz = osz == 8 ? 16 : osz * 2) {
            u64 v[24];
            int nv = ed_vals(osz, v);
            for (int i = 0; i < nv; i++)
                for (int mem = 0; mem < 2; mem++) {
                    u8 code[8];
                    int l = ed_pfx(code, osz, 1);
                    code[l++] = 0x0f;
                    code[l++] = opc;
                    code[l++] = mem ? 0x03 : 0xc1;
                    u64 r[16] = {0};
                    r[RAX] = ed_regval(osz, v[(i + 5) % nv]);
                    r[RCX] = ed_regval(osz, v[i]);
                    r[RBX] = DATA_VA + 0x4800;
                    if (mem) {
                        u8 sv[8] = {0};
                        memcpy(sv, &v[i], osz);
                        memcpy(ed_pat + 0x800, sv, osz);
                    }
                    u32 mask = op == 0 ? STATUS : CF | ZF;
                    ed_case(nm, osz, mem, code, l, r, (i & 1 ? CF : 0) | PF | AF | SF | OF | ZF, mask);
                }
        }
    }
}
static void edge_all(void) {
    for (int i = 0; i < 4096; i++)
        ed_pat[i] = (u8)(i * 73 + 19 ^ i >> 3);
    ed_alu();
    ed_rot();
    ed_shxd();
    ed_bt();
    ed_scan();
    ed_bitcnt();
}
