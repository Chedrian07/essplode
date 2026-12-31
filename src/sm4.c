// SPDX-License-Identifier: GPL-3.0-only
#include "sm4.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
enum { // opcodes
    ADD, AND, BREAK, BREAKC, CALL, CALLC, CASE, CONTINUE, CONTINUEC, CUT, DEFAULT, DERIV_RTX, DERIV_RTY, DISCARD, DIV, DP2, DP3, DP4, ELSE, EMIT,
    EMITTHENCUT, ENDIF, ENDLOOP, ENDSWITCH, EQ, EXP, FRC, FTOI, FTOU, GE, IADD, IF, IEQ, IGE, ILT, IMAD, IMAX, IMIN, IMUL, INE, INEG, ISHL, ISHR, ITOF,
    LABEL, LD, LD_MS, LOG, LOOP, LT, MAD, MIN, MAX, CUSTOMDATA, MOV, MOVC, MUL, NE, NOP, NOT, OR, RESINFO, RET, RETC, ROUND_NE, ROUND_NI, ROUND_PI,
    ROUND_Z, RSQ, SAMPLE, SAMPLE_C, SAMPLE_C_LZ, SAMPLE_L, SAMPLE_D, SAMPLE_B, SQRT, SWITCH, SINCOS, UDIV, ULT, UGE, UMUL, UMAD, UMAX, UMIN, USHR, UTOF,
    XOR, DCL_RESOURCE, DCL_CB, DCL_SAMPLER, DCL_INDEX_RANGE, DCL_GS_TOPO, DCL_GS_PRIM, DCL_MAXOUT, DCL_INPUT, DCL_INPUT_SGV, DCL_INPUT_SIV, DCL_INPUT_PS,
    DCL_INPUT_PS_SGV, DCL_INPUT_PS_SIV, DCL_OUTPUT, DCL_OUTPUT_SGV, DCL_OUTPUT_SIV, DCL_TEMPS, DCL_INDEXABLE, DCL_FLAGS, RES0, LOD, GATHER4, SAMPLE_POS,
    SAMPLE_INFO, RES1, HS_DECLS, HS_CP, HS_FORK, HS_JOIN, EMIT_S, CUT_S, EMITCUT_S, ICALL, BUFINFO, DX_C, DX_F, DY_C, DY_F, GATHER4_C, GATHER4_PO,
    GATHER4_PO_C, RCP, F32TOF16, F16TOF32, UADDC, USUBB, COUNTBITS, FIRSTBIT_HI, FIRSTBIT_LO, FIRSTBIT_SHI, UBFE, IBFE, BFI, BFREV, SWAPC, DCL_STREAM,
    DCL_FBODY, DCL_FTABLE, DCL_IFACE, DCL_ICP, DCL_OCP, DCL_TD, DCL_TP, DCL_TOP, DCL_MTF, DCL_HFC, DCL_HJC, DCL_GROUP, DCL_UAV, DCL_UAV_RAW, DCL_UAV_STR,
    DCL_TGSM_RAW, DCL_TGSM_STR, DCL_RAW, DCL_STR, LD_UAV, STORE_UAV, LD_RAW, STORE_RAW, LD_STR, STORE_STR, A_AND, A_OR, A_XOR, A_CMP, A_IADD, A_IMAX,
    A_IMIN, A_UMAX, A_UMIN, I_ALLOC, I_CONSUME, I_IADD, I_AND, I_OR, I_XOR, I_EXCH, I_CMP, I_IMAX, I_IMIN, I_UMAX, I_UMIN, SYNC, DCL_GS_INSTANCES = 206,
};
enum { T_TEMP, T_IN, T_OUT, T_X, T_IMM, T_IMM64, T_SAMP, T_RES, T_CB, T_ICB, T_LABEL, T_PRIMID, T_DEPTH, T_NULL, T_RAST, T_COV, T_CP_ID = 22, T_FORK_ID, T_JOIN_ID, T_ICP, T_OCP, T_PATCH, T_DOMAIN, T_UAV = 30, T_TGSM, T_TID, T_GID, T_TIG, T_INCOV, T_TIGF, T_GSID, T_DGE = 38, T_DLE };
enum { F, U, I };

typedef struct Op {
    int type, comps, mode, mask, swz[4], neg, abs, nidx, idx[3];
    int rel[3]; // index into Dec.rels, or -1
    u32 imm[4];
} Op;
typedef struct {
    const u32 *p, *end;
    char *s, *err;
    size_t n, cap;
    jmp_buf jb;
    SmInfo *in;
    const SmLink *l;
    int depth, nrel, nbuf, ntex, nsamp, epi, patch; // patch: in a hull shader's fork or join phase
    u32 io[3]; // registers named by any operand: inputs, outputs (control points of a hull shader), patch constants written
    Op rels[12];
    u32 tgstride[32], ntemp;
    uint8_t cmp[128], cnt[128], white[16], used[7][128]; // cmp: a texture that is compared; used: 1 + index into bind
    char tgdecl[4096];
} Dec;

static _Noreturn void fail(Dec *d, const char *f, ...) {
    va_list a;
    va_start(a, f);
    vsnprintf(d->err, 160, f, a);
    va_end(a);
    longjmp(d->jb, 1);
}
static void put(Dec *d, const char *f, ...) {
    for (;;) {
        va_list a;
        va_start(a, f);
        int k = vsnprintf(d->s + d->n, d->cap - d->n, f, a);
        va_end(a);
        if (d->n + k < d->cap) {
            d->n += k;
            return;
        }
        if (d->cap > 16 << 20)
            fail(d, "the result is too long");
        d->s = realloc(d->s, d->cap *= 2);
    }
}
static u32 next(Dec *d, const u32 *end) {
    if (d->p >= end)
        fail(d, "cut short");
    return *d->p++;
}

/* ---- operands ---- */
static void operand(Dec *d, const u32 *end, Op *o, int level) {
    u32 t = next(d, end), x = t;
    memset(o, 0, sizeof *o);
    if (level > 2)
        fail(d, "an index in an index in an index");
    o->type = t >> 12 & 255, o->comps = t & 3, o->mode = t >> 2 & 3, o->nidx = t >> 20 & 3;
    o->mask = o->comps == 2 ? (o->mode == 0 ? t >> 4 & 15 : 15) : 1;
    for (int k = 0; k < 4; k++)
        o->swz[k] = o->comps != 2 ? 0 : o->mode == 1 ? t >> (4 + 2 * k) & 3 : o->mode == 2 ? t >> 4 & 3 : k;
    while (x >> 31) {
        x = next(d, end);
        if ((x & 63) == 1)
            o->neg = x >> 6 & 1, o->abs = x >> 7 & 1;
    }
    if (o->type == T_IMM64)
        fail(d, "64-bit numbers");
    if (o->type == T_IMM) {
        if (o->comps == 2)
            for (int k = 0; k < 4; k++)
                o->imm[k] = next(d, end);
        else
            o->imm[0] = o->imm[1] = o->imm[2] = o->imm[3] = next(d, end);
        for (int k = 0; k < 4; k++)
            o->swz[k] = o->comps == 2 ? k : 0;
    }
    for (int k = 0; k < 3; k++)
        o->rel[k] = -1;
    for (int k = 0; k < o->nidx; k++) {
        int r = t >> (22 + 3 * k) & 7;
        if (r == 0 || r == 3)
            o->idx[k] = next(d, end);
        if (r == 1 || r == 4)
            fail(d, "a 64-bit index");
        if (r == 2 || r == 3) {
            if (d->nrel >= 12)
                fail(d, "too many indices");
            int m = d->nrel++;
            operand(d, end, &d->rels[m], level + 1);
            o->rel[k] = m;
        }
        if (o->idx[k] < 0 || o->idx[k] > 65535)
            fail(d, "index %d", o->idx[k]);
    }
    if (o->nidx == 1 && (o->type == T_IN || o->type == T_OUT)) // an index known only when it runs can be any register
        d->io[o->type == T_IN ? 0 : 1 + d->patch] |= o->rel[0] >= 0 || o->idx[0] > 31 ? ~0u : 1u << o->idx[0];
}
static const char xyzw[] = "xyzw";
static const char *tname(int t, int n) {
    static const char *a[3][5] = {{0, "float", "float2", "float3", "float4"}, {0, "uint", "uint2", "uint3", "uint4"}, {0, "int", "int2", "int3", "int4"}};
    return a[t][n];
}
static int count(int m) { return __builtin_popcount(m & 15); }
typedef struct { char s[900]; } Str;
static Str fmt(const char *f, ...) {
    Str r;
    va_list a;
    va_start(a, f);
    vsnprintf(r.s, sizeof r.s, f, a);
    va_end(a);
    return r;
}
static Str src(Dec *d, const Op *o, int t, int mask);
static Str index_(Dec *d, const Op *o, int k) {
    if (o->rel[k] < 0)
        return fmt("%d", o->idx[k]);
    Str r = src(d, &d->rels[o->rel[k]], U, 1);
    return o->idx[k] ? fmt("(%s+%du)", r.s, o->idx[k]) : r;
}
static SmBind *bound(Dec *d, int kind, int slot) {
    if (slot < 0 || slot > 127 || !d->used[kind][slot])
        fail(d, "resource %d of kind %d was not declared", slot, kind);
    return &d->in->bind[d->used[kind][slot] - 1];
}
/* The four-component register, as bits. */
static Str reg(Dec *d, const Op *o) {
    switch (o->type) {
    case T_TEMP:
        if (o->idx[0] >= (int)d->ntemp)
            fail(d, "r%d of %d", o->idx[0], d->ntemp);
        return fmt("r[%d]", o->idx[0]);
    case T_CP_ID: case T_FORK_ID: case T_JOIN_ID: case T_GSID: return fmt("uint4(instance)");
    case T_DOMAIN: return fmt("location");
    case T_PATCH: return fmt("rec(pc,uint(%s),pcn)", index_(d, o, 0).s);
    case T_IN: case T_ICP: case T_OCP:
        if (o->nidx == 2) {
            Str i = index_(d, o, 0), j = index_(d, o, 1);
            if (o->type == T_OCP || d->in->stage == SM_DS)
                return fmt("rec(cp+min(uint(%s),%uu)*cpn,uint(%s),cpn)", i.s, d->in->stage == SM_DS ? d->in->icp-1 : d->in->stage == SM_HS ? d->in->ocp-1 : 0, j.s);
            return fmt("rec(vin+min(uint(%s),width_-1u)*pitch,uint(%s),pitch-1u)", i.s, j.s);
        }
        return o->rel[0] < 0 && o->idx[0] < 32 ? fmt("v[%d]", o->idx[0]) : fmt("v[min(uint(%s),31u)]", index_(d, o, 0).s);
    case T_OUT: return o->rel[0] < 0 && o->idx[0] < 32 ? fmt("o[%d]", o->idx[0]) : fmt("o[min(uint(%s),31u)]", index_(d, o, 0).s);
    case T_X: return fmt("x%d[min(uint(%s),x%d_n-1u)]", o->idx[0], index_(d, o, 1).s, o->idx[0]);
    case T_CB: {
        SmBind *b = bound(d, SM_CB, o->idx[0]);
        Str i = index_(d, o, 1);
        return fmt("cbr(cb%d,uint(%s),sizes[%d])", o->idx[0], i.s, b->metal);
    }
    case T_ICB: return fmt("icb[min(uint(%s),icb_n-1u)]", index_(d, o, 0).s);
    case T_PRIMID: return fmt("uint4(primid)");
    case T_TID: return fmt("uint4(tid,0)");
    case T_GID: return fmt("uint4(gid,0)");
    case T_TIG: return fmt("uint4(tig,0)");
    case T_TIGF: return fmt("uint4(tigf)");
    case T_INCOV: return fmt("uint4(incov)");
    case T_DEPTH: case T_DGE: case T_DLE: return fmt("odepth");
    case T_COV: return fmt("ocov");
    }
    fail(d, "operand type %d", o->type);
}
static Str pick(Dec *d, const Op *o, const int *c, int n, int t) { // components c[0..n)
    Str r;
    if (o->type == T_IMM) {
        r = fmt("%s(", tname(U, n));
        for (int k = 0; k < n; k++)
            snprintf(r.s + strlen(r.s), 24, "%s0x%xu", k ? "," : "", o->imm[c[k]]);
        strcat(r.s, ")");
    } else {
        char w[5] = {0};
        for (int k = 0; k < n; k++)
            w[k] = xyzw[c[k]];
        r = fmt("%s.%s", reg(d, o).s, w);
    }
    if (t != U)
        r = fmt("as_type<%s>(%s)", tname(t, n), r.s);
    if (o->abs)
        r = fmt(t == F ? "fabs(%s)" : "abs(%s)", r.s);
    if (o->neg)
        r = t == U ? fmt("(~%s+1u)", r.s) : fmt("(-%s)", r.s);
    return r;
}
static Str src(Dec *d, const Op *o, int t, int mask) { // the components that a destination with this mask reads
    int c[4], n = 0;
    for (int k = 0; k < 4; k++)
        if (mask >> k & 1)
            c[n++] = o->swz[k];
    return pick(d, o, c, n, t);
}
static void dst(Dec *d, const Op *o, int t, int sat, const char *e) { // e has as many components as the mask
    int n = count(o->mask);
    char w[5] = {0};
    if (o->type == T_NULL || !n)
        return;
    for (int k = 0, j = 0; k < 4; k++)
        if (o->mask >> k & 1)
            w[j++] = xyzw[k];
    if ((o->type >= T_CP_ID && o->type <= T_DOMAIN) || o->type == T_GSID || o->type == T_PRIMID || o->type == T_IN || o->type == T_CB || o->type == T_ICB || o->type == T_IMM || (o->type >= T_TID && o->type <= T_TIGF))
        fail(d, "a write to an input");
    Str r = reg(d, o);
    if (sat)
        put(d, "%s.%s=as_type<%s>(sat(%s));\n", r.s, w, tname(U, n), e);
    else if (t != U)
        put(d, "%s.%s=as_type<%s>(%s(%s));\n", r.s, w, tname(U, n), tname(t, n), e);
    else
        put(d, "%s.%s=%s(%s);\n", r.s, w, tname(U, n), e);
}

/* ---- declarations ---- */
static SmBind *bind(Dec *d, int kind, u32 slot) {
    if (slot > 127 || d->in->nbind >= 96 || d->used[kind][slot])
        fail(d, "resource %u of kind %d cannot be declared", slot, kind);
    SmBind *b = &d->in->bind[d->in->nbind++];
    d->used[kind][slot] = d->in->nbind;
    *b = (SmBind){.kind = kind, .slot = slot};
    b->metal = kind == SM_TEX || kind == SM_UAVTEX ? d->ntex++ : kind == SM_SAMP ? d->nsamp++ : d->nbuf++;
    return b;
}
static int rtype(u32 t) { t &= 15; return t == 3 ? 3 : t == 4 ? 4 : 5; }
static const char *elem(int t) { return t == 3 ? "int" : t == 4 ? "uint" : "float"; }
static void declare(Dec *d, int op, u32 tok, const u32 *end) {
    SmInfo *in = d->in;
    Op o;
    switch (op) {
    case DCL_GS_TOPO: if (!in->topology) in->topology = tok >> 11 & 63; break;
    case DCL_GS_PRIM: in->primitive = tok >> 11 & 63; break;
    case DCL_MAXOUT: in->maxout = next(d, end); break;
    case DCL_GS_INSTANCES: in->instances = next(d, end); break;
    case DCL_ICP: in->icp = tok >> 11 & 63; break;
    case DCL_OCP: in->ocp = tok >> 11 & 63; break;
    case DCL_TD: in->domain = tok >> 11 & 3; break;
    case DCL_TP: in->partition = tok >> 11 & 7; break;
    case DCL_TOP: in->topology = tok >> 11 & 7; break;
    case HS_CP: case HS_FORK: case HS_JOIN:
        if (in->phases >= 64 || (op == HS_CP && (in->phases || in->ocp - 1 >= 32)))
            fail(d, "hull phase");
        in->control |= op == HS_CP;
        in->phase[in->phases++] = op == HS_CP ? in->ocp : 1;
        break;
    case DCL_HFC: case DCL_HJC: {
        u32 n = next(d, end);
        if (!in->phases || n - 1 >= 32)
            fail(d, "hull instances");
        in->phase[in->phases - 1] = n;
        break;
    }
    case DCL_RESOURCE: case DCL_UAV: {
        operand(d, end, &o, 0);
        SmBind *b = bind(d, op == DCL_UAV ? SM_UAVTEX : SM_TEX, o.idx[0]);
        b->dim = tok >> 11 & 31, b->type = rtype(next(d, end));
        if (op == DCL_RESOURCE)
            b->depth = d->cmp[o.idx[0] & 127] && !(o.idx[0] < 32 && d->l->color >> o.idx[0] & 1);
        if (b->dim < 1 || b->dim > 10)
            fail(d, "resource dimension %d", b->dim);
        break;
    }
    case DCL_RAW: case DCL_UAV_RAW: operand(d, end, &o, 0); bind(d, op == DCL_RAW ? SM_SRVBUF : SM_UAVBUF, o.idx[0]); break;
    case DCL_STR: case DCL_UAV_STR: operand(d, end, &o, 0); bind(d, op == DCL_STR ? SM_SRVBUF : SM_UAVBUF, o.idx[0])->stride = next(d, end); if (op == DCL_UAV_STR && d->cnt[o.idx[0] & 127]) bind(d, SM_COUNTER, o.idx[0]); break;
    case DCL_CB: operand(d, end, &o, 0); if (o.idx[1] > 4096) fail(d, "constant buffer size"); bind(d, SM_CB, o.idx[0])->size = o.idx[1] ? o.idx[1] : 4096; break;
    case DCL_SAMPLER: {
        operand(d, end, &o, 0);
        bind(d, SM_SAMP, o.idx[0])->type = tok >> 11 & 15;
        if (o.idx[0] < 16 && d->l->border >> o.idx[0] & 1) {
            int k = 0;
            for (int j = 0; j < 16; j++)
                k += !!d->white[j];
            d->white[o.idx[0]] = 16 - k; // 1 + its number
        }
        break;
    }
    case DCL_TEMPS: {
        u32 n = next(d, end);
        if (n > 4096) fail(d, "%u temporaries", n);
        if (n > d->ntemp) d->ntemp = n;
        break;
    }
    case DCL_GROUP: for (int k = 0; k < 3; k++) if ((in->group[k] = next(d, end)) - 1 > 1023) fail(d, "thread group"); break;
    case DCL_TGSM_RAW: case DCL_TGSM_STR: {
        operand(d, end, &o, 0);
        u32 a = next(d, end), n = op == DCL_TGSM_STR ? next(d, end) : 1;
        if (o.idx[0] > 31 || a > 32768 || n > 32768 || a * n > 32768 || !(a * n))
            fail(d, "shared memory");
        d->tgstride[o.idx[0]] = op == DCL_TGSM_STR ? a : 1;
        if (strlen(d->tgdecl) > sizeof d->tgdecl - 100) fail(d, "shared declarations");
        snprintf(d->tgdecl + strlen(d->tgdecl), 100, "threadgroup uint g%d[%u];const uint g%d_n=%u;\n", o.idx[0], a * n / 4 + 1, o.idx[0], a * n);
        break;
    }
    }
}

/* ---- textures ---- */
static void tex_decl(Dec *d, const SmBind *b, const char *access) {
    static const char *c[11] = {0, "texture_buffer", "texture2d", "texture2d", "texture2d_ms", "texture3d", "texturecube", "texture2d_array", "texture2d_array", "texture2d_ms_array", "texturecube_array"};
    static const char *z[11] = {0, 0, "depth2d", "depth2d", "depth2d_ms", 0, "depthcube", "depth2d_array", "depth2d_array", "depth2d_ms_array", "depthcube_array"};
    if (b->depth && z[b->dim])
        put(d, "%s<float> t%d [[texture(%d)]]", z[b->dim], b->slot, b->metal);
    else
        put(d, "%s<%s%s> %s%d [[texture(%d)]]", c[b->dim], elem(b->type), access, b->kind == SM_TEX ? "t" : "ut", b->slot, b->metal);
}
static Str coord(Dec *d, const Op *o, int dim) { // floating point, for sampling
    int c[4] = {o->swz[0], o->swz[1], o->swz[2], o->swz[3]};
    switch (dim) {
    case 2: return fmt("float2(%s,0.5)", pick(d, o, c, 1, F).s);
    case 3: return pick(d, o, c, 2, F);
    case 5: case 6: return pick(d, o, c, 3, F);
    case 7: return fmt("float2(%s,0.5),layer(%s)", pick(d, o, c, 1, F).s, pick(d, o, c + 1, 1, F).s);
    case 8: return fmt("%s,layer(%s)", pick(d, o, c, 2, F).s, pick(d, o, c + 2, 1, F).s);
    case 10: return fmt("%s,layer(%s)", pick(d, o, c, 3, F).s, pick(d, o, c + 3, 1, F).s);
    }
    fail(d, "sampling a resource of dimension %d", dim);
}
static Str texel(Dec *d, const Op *o, int dim, const int *off) { // whole numbers; the level of detail is left out
    int c[4] = {o->swz[0], o->swz[1], o->swz[2], o->swz[3]};
    switch (dim) {
    case 1: return pick(d, o, c, 1, U);
    case 2: return fmt("uint2(%s+%du,0)", pick(d, o, c, 1, U).s, off[0]);
    case 3: case 4: return off[0] || off[1] ? fmt("(%s+uint2(int2(%d,%d)))", pick(d, o, c, 2, U).s, off[0], off[1]) : pick(d, o, c, 2, U);
    case 5: return fmt("(%s+uint3(int3(%d,%d,%d)))", pick(d, o, c, 3, U).s, off[0], off[1], off[2]);
    case 7: return fmt("uint2(%s+%du,0),%s", pick(d, o, c, 1, U).s, off[0], pick(d, o, c + 1, 1, U).s);
    case 8: case 9: return fmt("(%s+uint2(int2(%d,%d))),%s", pick(d, o, c, 2, U).s, off[0], off[1], pick(d, o, c + 2, 1, U).s);
    }
    fail(d, "loading from a resource of dimension %d", dim);
}
static Str offset(int dim, const int *f) {
    if (!f[0] && !f[1] && !f[2])
        return fmt("");
    return dim == 5 ? fmt(",int3(%d,%d,%d)", f[0], f[1], f[2]) : dim == 6 || dim == 10 ? fmt("") : fmt(",int2(%d,%d)", f[0], f[1]);
}
static void result(Dec *d, const Op *to, const Op *res, int type, int sat, const char *e) { // a texture's four components through its swizzle
    char w[5] = {0};
    for (int k = 0, j = 0; k < 4; k++)
        if (to->mask >> k & 1)
            w[j++] = xyzw[res->swz[k]];
    if (*w)
        dst(d, to, type, sat, fmt("%s(%s).%s", tname(type, 4), e, w).s);
}

/* ---- buffers: raw, structured and shared memory ---- */
typedef struct { Str p, n; const char *space; } Buf;
static Buf buffer(Dec *d, const Op *o) {
    Buf b;
    int s = o->idx[0];
    if (o->type == T_TGSM) {
        if (s > 31 || !d->tgstride[s])
            fail(d, "g%d was not declared", s);
        return (Buf){fmt("g%d", s), fmt("g%d_n", s), "threadgroup"};
    }
    if (o->type != T_RES && o->type != T_UAV)
        fail(d, "not a buffer");
    SmBind *x = bound(d, o->type == T_RES ? SM_SRVBUF : SM_UAVBUF, s);
    b.p = fmt("%s%d", o->type == T_RES ? "tb" : "ub", s), b.n = fmt("sizes[%d]", x->metal), b.space = o->type == T_RES ? "device const" : "device";
    return b;
}
static u32 stride(Dec *d, const Op *o) { return o->type == T_TGSM ? d->tgstride[o->idx[0] & 31] : bound(d, o->type == T_RES ? SM_SRVBUF : SM_UAVBUF, o->idx[0])->stride; }
static void load(Dec *d, const Op *to, const char *at, const Op *b) {
    Buf x = buffer(d, b);
    put(d, "{uint a=%s;uint4 q=0;", at);
    for (int k = 0; k < 4; k++) {
        int need = 0;
        for (int j = 0; j < 4; j++)
            need |= to->mask >> j & 1 && b->swz[j] == k;
        if (need)
            put(d, "if(ulong(a)+%du<%s)q.%c=%s[(a>>2)+%d];", k * 4 + 3, x.n.s, xyzw[k], x.p.s, k);
    }
    result(d, to, b, U, 0, "q");
    put(d, "}\n");
}
static void store(Dec *d, const Op *to, const char *at, const Op *v) {
    Buf x = buffer(d, to);
    put(d, "{uint a=%s;uint4 q=%s;", at, src(d, v, U, 15).s);
    for (int k = 0; k < 4; k++)
        if (to->mask >> k & 1)
            put(d, "if(ulong(a)+%du<%s)%s[(a>>2)+%d]=q.%c;", k * 4 + 3, x.n.s, x.p.s, k, xyzw[k]);
    put(d, "}\n");
}

/* ---- instructions ---- */
static void epilogue(Dec *d) { put(d, "{EPILOGUE}\n"); d->epi = 1; }
static void cmp(Dec *d, Op *o, int t, const char *c) {
    int m = o[0].mask, n = count(m);
    dst(d, &o[0], U, 0, fmt("select(%s(0u),%s(~0u),%s%s%s)", tname(U, n), tname(U, n), src(d, &o[1], t, m).s, c, src(d, &o[2], t, m).s).s);
}
static void atomic(Dec *d, int op, Op *o, int nop) {
    int imm = op >= I_IADD, ret = imm ? 1 : 0;
    Op *to = imm ? &o[0] : 0, *b = &o[ret], *at = &o[ret + 1], *v = &o[ret + 2];
    static const char *f[] = {"and", "or", "xor", 0, "add", "max", "min", "max", "min"}, *g[] = {"add", "and", "or", "xor", 0, 0, "max", "min", "max", "min"};
    const char *fn = imm ? g[op - I_IADD] : f[op - A_AND];
    int sgn = op == A_IMAX || op == A_IMIN || op == I_IMAX || op == I_IMIN, cas = op == A_CMP || op == I_CMP;
    (void)nop;
    const char *t = sgn ? "int" : "uint";
    if (b->type == T_UAV && b->idx[0] < 128 && d->used[SM_UAVTEX][b->idx[0]]) {
        SmBind *x = bound(d, SM_UAVTEX, b->idx[0]);
        int z[3] = {0};
        Str c = texel(d, at, x->dim, z);
        if (cas)
            put(d, "{uint4 e=%s;ut%d.atomic_compare_exchange_weak(%s,&e,uint4(%s));", src(d, v, U, 1).s, x->slot, c.s, src(d, v + 1, U, 1).s);
        else
            put(d, "{uint4 e=uint4(ut%d.atomic_%s%s(%s,%s4(%s)));", x->slot, fn ? "fetch_" : "exchange", fn ? fn : "", c.s, elem(x->type), src(d, v, x->type == 3 ? I : U, 1).s);
        if (imm && to->type != T_NULL)
            dst(d, to, U, 0, fmt("%s(e.x)", tname(U, count(to->mask))).s);
        put(d, "}\n");
        return;
    }
    Buf x = buffer(d, b);
    u32 st = b->type == T_TGSM ? (d->tgstride[b->idx[0] & 31] == 1 ? 0 : d->tgstride[b->idx[0] & 31]) : stride(d, b);
    Str a = st ? fmt("%s*%uu+%s", pick(d, at, (int[]){at->swz[0]}, 1, U).s, st, pick(d, at, (int[]){at->swz[1]}, 1, U).s) : pick(d, at, (int[]){at->swz[0]}, 1, U);
    put(d, "{uint a=%s;uint e=0;if(ulong(a)+3u<%s){", a.s, x.n.s);
    if (cas)
        put(d, "uint w=%s;e=w;while(!atomic_compare_exchange_weak_explicit((%s atomic_uint*)&%s[a>>2],&e,%s,memory_order_relaxed,memory_order_relaxed)&&e==w);", src(d, v, U, 1).s, x.space, x.p.s, src(d, v + 1, U, 1).s);
    else
        put(d, "e=uint(atomic_%s%s_explicit((%s atomic_%s*)&%s[a>>2],%s,memory_order_relaxed));", fn ? "fetch_" : "exchange", fn ? fn : "", x.space, t, x.p.s, src(d, v, sgn ? I : U, 1).s);
    put(d, "}");
    if (imm)
        dst(d, to, U, 0, fmt("%s(e)", tname(U, count(to->mask))).s);
    put(d, "}\n");
}
static void texture(Dec *d, int op, u32 tok, Op *o, int nop, const int *off) {
    Op *r = &o[2], *s = &o[3];
    int sat = tok >> 13 & 1, c0[1];
    if (op == GATHER4_PO || op == GATHER4_PO_C)
        r = &o[3], s = &o[4];
    if (nop < 3 || r->type != T_RES)
        fail(d, "a texture operand is missing");
    SmBind *t = bound(d, SM_TEX, r->idx[0]);
    int ty = t->type == 3 ? I : t->type == 4 ? U : F, z = t->depth;
    Str e;
    if (op == LD || op == LD_MS) {
        Str c = texel(d, &o[1], t->dim, off);
        if (t->dim == 1)
            e = fmt("(%s<t%d.get_width()?t%d.read(%s):0)", c.s, t->slot, t->slot, c.s);
        else if (op == LD_MS || t->dim == 4 || t->dim == 9)
            e = nop > 3 ? fmt("t%d.read(%s,%s)", t->slot, c.s, src(d, &o[3], U, 1).s) : fmt("t%d.read(%s,0)", t->slot, c.s);
        else
            e = fmt("t%d.read(%s,%s)", t->slot, c.s, (c0[0] = o[1].swz[3], pick(d, &o[1], c0, 1, U)).s);
        result(d, &o[0], r, ty, sat, z ? fmt("float4(%s,0,0,1)", e.s).s : e.s);
        return;
    }
    if (s->type != T_SAMP || nop < 4)
        fail(d, "a sampler is missing");
    bound(d, SM_SAMP, s->idx[0]);
    Str c = coord(d, &o[1], t->dim), f = offset(t->dim, off);
    const char *g = t->dim == 5 ? "3d" : t->dim == 6 || t->dim == 10 ? "cube" : "2d";
    int gn = t->dim == 5 || t->dim == 6 || t->dim == 10 ? 7 : 3;
    switch (op) {
    case SAMPLE: e = fmt("t%d.sample(s%d,%s%s)", t->slot, s->idx[0], c.s, f.s); break;
    case SAMPLE_L: e = fmt("t%d.sample(s%d,%s,level(%s)%s)", t->slot, s->idx[0], c.s, src(d, &o[4], F, 1).s, f.s); break;
    case SAMPLE_B: e = fmt("t%d.sample(s%d,%s,bias(%s)%s)", t->slot, s->idx[0], c.s, src(d, &o[4], F, 1).s, f.s); break;
    case SAMPLE_D:
        if (t->dim == 2 || t->dim == 7)
            e = fmt("t%d.sample(s%d,%s,gradient2d(float2(%s,0),float2(%s,0))%s)", t->slot, s->idx[0], c.s, src(d, &o[4], F, 1).s, src(d, &o[5], F, 1).s, f.s);
        else
            e = fmt("t%d.sample(s%d,%s,gradient%s(%s,%s)%s)", t->slot, s->idx[0], c.s, g, src(d, &o[4], F, gn).s, src(d, &o[5], F, gn).s, f.s);
        break;
    case SAMPLE_C: case SAMPLE_C_LZ:
        if (!z && s->idx[0] < 16 && (t->dim == 3 || t->dim == 8)) { // no depth format: Metal does not compare it
            e = fmt("filtered(t%d.gather(s%d,%s%s),%s,sizes[%d],%s*float2(t%d.get_width(),t%d.get_height()))", t->slot, s->idx[0], c.s, f.s, src(d, &o[4], F, 1).s, SM_FUNC + s->idx[0], pick(d, &o[1], o[1].swz, 2, F).s, t->slot, t->slot);
            break;
        }
        if (!z || t->dim == 5)
            fail(d, "a comparison with a texture that has no depth form");
        e = fmt("t%d.sample_compare(s%d,%s,%s%s%s)", t->slot, s->idx[0], c.s, src(d, &o[4], F, 1).s, op == SAMPLE_C_LZ ? ",level(0)" : "", f.s);
        break;
    case LOD:
        c = pick(d, &o[1], o[1].swz, t->dim == 2 || t->dim == 7 ? 1 : gn == 7 ? 3 : 2, F);
        if (t->dim == 2 || t->dim == 7)
            c = fmt("float2(%s,0)", c.s);
        e = fmt("float4(t%d.calculate_clamped_lod(s%d,%s),t%d.calculate_unclamped_lod(s%d,%s),0,0)", t->slot, s->idx[0], c.s, t->slot, s->idx[0], c.s);
        result(d, &o[0], r, F, sat, e.s);
        return;
    case GATHER4: case GATHER4_C: case GATHER4_PO: case GATHER4_PO_C: {
        int po = op == GATHER4_PO || op == GATHER4_PO_C;
        Str fo = t->dim == 6 || t->dim == 10 ? fmt("") : po ? fmt(",%s", pick(d, &o[2], o[2].swz, 2, I).s) : fmt(",int2(%d,%d)", off[0], off[1]);
        if ((op == GATHER4_C || op == GATHER4_PO_C) && !z && s->idx[0] < 16)
            e = fmt("compared(t%d.gather(s%d,%s%s),%s,sizes[%d])", t->slot, s->idx[0], c.s, fo.s, src(d, &o[po ? 5 : 4], F, 1).s, SM_FUNC + s->idx[0]);
        else if (op == GATHER4_C || op == GATHER4_PO_C)
            e = fmt("t%d.gather_compare(s%d,%s,%s%s)", t->slot, s->idx[0], c.s, src(d, &o[po ? 5 : 4], F, 1).s, fo.s);
        else if (z)
            e = fmt("t%d.gather(s%d,%s%s)", t->slot, s->idx[0], c.s, fo.s);
        else
            e = fmt("t%d.gather(s%d,%s%s,component::%c)", t->slot, s->idx[0], c.s, fo.s, xyzw[s->swz[0]]);
        result(d, &o[0], r, ty, sat, e.s);
        return;
    }
    default: fail(d, "texture instruction %d", op);
    }
    if (op >= SAMPLE && s->idx[0] < 16 && d->white[s->idx[0]] && !z && op != SAMPLE_C && op != SAMPLE_C_LZ) { // its share is what a white border adds
        Str w = e;
        char *q = strstr(w.s, ".sample(s");
        if (q)
            q[8] = 'w', e = fmt("bordered(%s,%s,sizes+%d)", e.s, w.s, SM_BORDER + 4 * s->idx[0]);
    }
    if (op == SAMPLE_C || op == SAMPLE_C_LZ)
        e = fmt("float4(%s)", e.s);
    else if (z)
        e = fmt("float4(%s,0,0,1)", e.s);
    result(d, &o[0], r, ty, sat, e.s);
}
static void resinfo(Dec *d, u32 tok, Op *o) {
    int uav = o[2].type == T_UAV, rt = tok >> 11 & 3;
    SmBind *t = bound(d, uav ? SM_UAVTEX : SM_TEX, o[2].idx[0]);
    Str n = fmt("%s%d", uav ? "ut" : "t", t->slot), l = uav || t->dim == 4 || t->dim == 9 ? fmt("") : src(d, &o[1], U, 1), w = fmt("%s.get_width(%s)", n.s, l.s), h = fmt("%s.get_height(%s)", n.s, l.s), m = uav || t->dim == 4 || t->dim == 9 ? fmt("1u") : fmt("%s.get_num_mip_levels()", n.s), e;
    switch (t->dim) {
    case 2: e = fmt("uint4(%s,0,0,%s)", w.s, m.s); break;
    case 3: case 4: case 6: e = fmt("uint4(%s,%s,0,%s)", w.s, h.s, m.s); break;
    case 5: e = fmt("uint4(%s,%s,%s.get_depth(%s),%s)", w.s, h.s, n.s, l.s, m.s); break;
    case 7: e = fmt("uint4(%s,%s.get_array_size(),0,%s)", w.s, n.s, m.s); break;
    case 8: case 9: case 10: e = fmt("uint4(%s,%s,%s.get_array_size(),%s)", w.s, h.s, n.s, m.s); break;
    default: fail(d, "the size of a resource of dimension %d", t->dim);
    }
    if (rt == 2)
        result(d, &o[0], &o[2], U, 0, e.s);
    else
        result(d, &o[0], &o[2], F, 0, rt == 1 ? fmt("rcpdim(%s)", e.s).s : fmt("float4(%s)", e.s).s);
}
static const struct { uint8_t t, n; const char *f; } simple[] = { // result and operand type, operands; A to C stand for them
    [ADD] = {F, 2, "A+B"}, [AND] = {U, 2, "A&B"}, [DERIV_RTX] = {F, 1, "dfdx(A)"}, [DERIV_RTY] = {F, 1, "dfdy(A)"}, [DIV] = {F, 2, "A/B"}, [EXP] = {F, 1, "exp2(A)"},
    [FRC] = {F, 1, "fract(A)"}, [IADD] = {U, 2, "A+B"}, [IMAD] = {U, 3, "A*B+C"}, [IMAX] = {I, 2, "max(A,B)"}, [IMIN] = {I, 2, "min(A,B)"}, [INEG] = {I, 1, "-A"},
    [ISHL] = {U, 2, "A<<(B&31u)"}, [ISHR] = {I, 2, "A>>(B&31)"}, [LOG] = {F, 1, "log2(A)"}, [MAD] = {F, 3, "A*B+C"}, [MIN] = {F, 2, "fmin(A,B)"}, [MAX] = {F, 2, "fmax(A,B)"},
    [MUL] = {F, 2, "A*B"}, [NOT] = {U, 1, "~A"}, [OR] = {U, 2, "A|B"}, [ROUND_NE] = {F, 1, "rint(A)"}, [ROUND_NI] = {F, 1, "floor(A)"}, [ROUND_PI] = {F, 1, "ceil(A)"},
    [ROUND_Z] = {F, 1, "trunc(A)"}, [RSQ] = {F, 1, "rsqrt(A)"}, [SQRT] = {F, 1, "sqrt(A)"}, [UMAD] = {U, 3, "A*B+C"}, [UMAX] = {U, 2, "max(A,B)"}, [UMIN] = {U, 2, "min(A,B)"},
    [USHR] = {U, 2, "A>>(B&31u)"}, [XOR] = {U, 2, "A^B"}, [DX_C] = {F, 1, "dfdx(A)"}, [DX_F] = {F, 1, "dfdx(A)"}, [DY_C] = {F, 1, "dfdy(A)"}, [DY_F] = {F, 1, "dfdy(A)"},
    [RCP] = {F, 1, "1.0f/(A)"}, [COUNTBITS] = {U, 1, "popcount(A)"}, [FIRSTBIT_HI] = {U, 1, "bithi(A)"}, [FIRSTBIT_LO] = {U, 1, "bitlo(A)"}, [FIRSTBIT_SHI] = {U, 1, "bitshi(A)"},
    [UBFE] = {U, 3, "ubfe(A,B,C)"}, [IBFE] = {U, 3, "ibfe(A,B,C)"}, [BFREV] = {U, 1, "reverse_bits(A)"}, [F32TOF16] = {F, 1, 0}, [F16TOF32] = {U, 1, 0},
};
static void instruction(Dec *d, int op, u32 tok, Op *o, int nop, const int *off) {
    int sat = tok >> 13 & 1, nz = tok >> 18 & 1, m = o[0].mask, n = count(m);
#define NEED(N) if (nop < (N)) fail(d, "instruction %d has %d operands", op, nop)
#define TEST(O) fmt("%s%s0u", src(d, &(O), U, 1).s, nz ? "!=" : "==").s
    if (op < (int)(sizeof simple / sizeof *simple) && simple[op].f) {
        NEED(1 + simple[op].n);
        int t = simple[op].t;
        char e[3000], *q = e;
        for (const char *f = simple[op].f; *f && q < e + 2900; f++)
            if (*f >= 'A' && *f <= 'C') {
                int z = snprintf(q, e + sizeof e - q, "%s", src(d, &o[*f - 'A' + 1], t, m).s);
                if (z < 0 || z >= e + sizeof e - q) fail(d, "expression too long");
                q += z;
            } else
                *q++ = *f;
        *q = 0;
        if (n)
            dst(d, &o[0], t, sat && t == F, e);
        return;
    }
    switch (op) {
    case NOP: case DCL_INDEX_RANGE: case DCL_FLAGS: return;
    case MOV: {
        NEED(2);
        int t = sat || o[1].neg || o[1].abs ? F : U;
        dst(d, &o[0], t, sat, n ? src(d, &o[1], t, m).s : "");
        return;
    }
    case MOVC: {
        NEED(4);
        int t = sat || o[2].neg || o[2].abs || o[3].neg || o[3].abs ? F : U;
        if (n)
            dst(d, &o[0], t, sat, fmt("select(%s,%s,%s!=0u)", src(d, &o[3], t, m).s, src(d, &o[2], t, m).s, src(d, &o[1], U, m).s).s);
        return;
    }
    case SWAPC: {
        NEED(5);
        put(d, "{uint4 c=%s,a=%s,b=%s;", src(d, &o[2], U, 15).s, src(d, &o[3], o[3].neg | o[3].abs ? F : U, 15).s, src(d, &o[4], U, 15).s);
        for (int k = 0; k < 2; k++) {
            char w[5] = {0};
            for (int i = 0, j = 0; i < 4; i++)
                if (o[k].mask >> i & 1)
                    w[j++] = xyzw[i];
            dst(d, &o[k], U, 0, fmt(k ? "select(b,a,c!=0u).%s" : "select(a,b,c!=0u).%s", w).s);
        }
        put(d, "}\n");
        return;
    }
    case DP2: case DP3: case DP4: {
        NEED(3);
        int w = op == DP2 ? 3 : op == DP3 ? 7 : 15;
        if (n)
            dst(d, &o[0], F, sat, fmt("%s(dot(%s,%s))", tname(F, n), src(d, &o[1], F, w).s, src(d, &o[2], F, w).s).s);
        return;
    }
    case EQ: NEED(3); cmp(d, o, F, "=="); return;
    case NE: NEED(3); cmp(d, o, F, "!="); return;
    case LT: NEED(3); cmp(d, o, F, "<"); return;
    case GE: NEED(3); cmp(d, o, F, ">="); return;
    case IEQ: NEED(3); cmp(d, o, U, "=="); return;
    case INE: NEED(3); cmp(d, o, U, "!="); return;
    case ILT: NEED(3); cmp(d, o, I, "<"); return;
    case IGE: NEED(3); cmp(d, o, I, ">="); return;
    case ULT: NEED(3); cmp(d, o, U, "<"); return;
    case UGE: NEED(3); cmp(d, o, U, ">="); return;
    case FTOI: NEED(2); dst(d, &o[0], I, 0, fmt("toint(%s)", src(d, &o[1], F, m).s).s); return;
    case FTOU: NEED(2); dst(d, &o[0], U, 0, fmt("touint(%s)", src(d, &o[1], F, m).s).s); return;
    case ITOF: NEED(2); dst(d, &o[0], F, sat, fmt("%s(%s)", tname(F, n), src(d, &o[1], I, m).s).s); return;
    case UTOF: NEED(2); dst(d, &o[0], F, sat, fmt("%s(%s)", tname(F, n), src(d, &o[1], U, m).s).s); return;
    case F32TOF16: case F16TOF32: {
        NEED(2);
        Str e = fmt("%s(", tname(op == F32TOF16 ? U : F, n));
        for (int k = 0, f = 0; k < 4; k++)
            if (m >> k & 1)
                strcat(e.s, fmt(op == F32TOF16 ? "%stof16(%s)" : "%sfloat(as_type<half2>(%s).x)", f++ ? "," : "", src(d, &o[1], op == F32TOF16 ? F : U, 1 << k).s).s);
        strcat(e.s, ")");
        dst(d, &o[0], op == F32TOF16 ? U : F, 0, e.s);
        return;
    }
    case SINCOS:
        NEED(3);
        put(d, "{float4 a=%s;", src(d, &o[2], F, 15).s);
        for (int k = 0; k < 2; k++)
            if (o[k].type != T_NULL) {
                char w[5] = {0};
                for (int i = 0, j = 0; i < 4; i++)
                    if (o[k].mask >> i & 1)
                        w[j++] = xyzw[i];
                dst(d, &o[k], F, sat, fmt("%s(a.%s)", k ? "cos" : "sin", w).s);
            }
        put(d, "}\n");
        return;
    case IMUL: case UMUL: case UDIV: case UADDC: case USUBB: {
        NEED(4);
        int t = op == IMUL ? I : U;
        put(d, "{%s a=%s,b=%s;", tname(t, 4), src(d, &o[2], t, 15).s, src(d, &o[3], t, 15).s);
        static const char *f[5][2] = {{"mulhi(a.#,b.#)", "a.#*b.#"}, {"select(a.#/b.#,~b.#,b.#==0u)", "select(a.#%b.#,~b.#,b.#==0u)"}, {"a.#+b.#", "select(b.#&0u,b.#|1u,a.#+b.#<a.#)"}, {"a.#-b.#", "select(b.#&0u,b.#|1u,a.#<b.#)"}};
        int which = op == IMUL || op == UMUL ? 0 : op == UDIV ? 1 : op == UADDC ? 2 : 3;
        for (int k = 0; k < 2; k++)
            if (o[k].type != T_NULL) {
                char w[5] = {0}, e[200], *q = e;
                for (int i = 0, j = 0; i < 4; i++)
                    if (o[k].mask >> i & 1)
                        w[j++] = xyzw[i];
                for (const char *c = f[which][k]; *c; c++)
                    if (*c == '#')
                        q += sprintf(q, "%s", w);
                    else
                        *q++ = *c;
                *q = 0;
                dst(d, &o[k], t, 0, e);
            }
        put(d, "}\n");
        return;
    }
    case BFI:
        NEED(5);
        dst(d, &o[0], U, 0, fmt("bfi(%s,%s,%s,%s)", src(d, &o[1], U, m).s, src(d, &o[2], U, m).s, src(d, &o[3], U, m).s, src(d, &o[4], U, m).s).s);
        return;
    case IF: NEED(1); d->depth++; put(d, "if(%s){\n", TEST(o[0])); return;
    case ELSE: put(d, "}else{\n"); return;
    case LOOP: d->depth++; put(d, "for(;;){\n"); return;
    case SWITCH: NEED(1); d->depth++; put(d, "switch(%s){\n", src(d, &o[0], U, 1).s); return;
    case CASE: NEED(1); put(d, "case %s:\n", o[0].type == T_IMM ? fmt("%uu", o[0].imm[0]).s : "0u"); return;
    case DEFAULT: put(d, "default:\n"); return;
    case ENDIF: case ENDLOOP: case ENDSWITCH:
        if (--d->depth < 0)
            fail(d, "a block ends that never began");
        put(d, "}\n");
        return;
    case BREAK: put(d, "break;\n"); return;
    case BREAKC: NEED(1); put(d, "if(%s)break;\n", TEST(o[0])); return;
    case CONTINUE: put(d, "continue;\n"); return;
    case CONTINUEC: NEED(1); put(d, "if(%s)continue;\n", TEST(o[0])); return;
    case RET: epilogue(d); return;
    case RETC: NEED(1); put(d, "if(%s)", TEST(o[0])); epilogue(d); return;
    case DISCARD: NEED(1); put(d, "if(%s)discard_fragment();\n", TEST(o[0])); return;
    case SAMPLE: case SAMPLE_B: case SAMPLE_C: case SAMPLE_C_LZ: case SAMPLE_D: case SAMPLE_L: case LD: case LD_MS: case LOD: case GATHER4: case GATHER4_C: case GATHER4_PO: case GATHER4_PO_C: {
        static const uint8_t need[] = {[SAMPLE] = 4, [SAMPLE_B] = 5, [SAMPLE_C] = 5, [SAMPLE_C_LZ] = 5, [SAMPLE_D] = 6, [SAMPLE_L] = 5, [LD] = 3, [LD_MS] = 4, [LOD] = 4, [GATHER4] = 4, [GATHER4_C] = 5, [GATHER4_PO] = 5, [GATHER4_PO_C] = 6};
        NEED(need[op]);
        texture(d, op, tok, o, nop, off);
        return;
    }
    case RESINFO: NEED(3); resinfo(d, tok, o); return;
    case SAMPLE_INFO: {
        NEED(2);
        Str e = o[1].type == T_RAST ? fmt("1u") : fmt("t%d.get_num_samples()", bound(d, SM_TEX, o[1].idx[0])->slot);
        if (tok >> 11 & 1)
            result(d, &o[0], &o[1], U, 0, fmt("uint4(%s,0,0,0)", e.s).s);
        else
            result(d, &o[0], &o[1], F, 0, fmt("float4(%s,0,0,0)", e.s).s);
        return;
    }
    case SAMPLE_POS: NEED(1); if (n) dst(d, &o[0], F, 0, fmt("%s(0)", tname(F, n)).s); return;
    case BUFINFO: {
        NEED(2);
        if (o[1].idx[0] < 128 && d->used[o[1].type == T_UAV ? SM_UAVTEX : SM_TEX][o[1].idx[0]])
            result(d, &o[0], &o[1], U, 0, fmt("uint4(%s%d.get_width())", o[1].type == T_UAV ? "ut" : "t", o[1].idx[0]).s);
        else {
            u32 s = stride(d, &o[1]);
            result(d, &o[0], &o[1], U, 0, fmt("uint4(%s/%uu)", buffer(d, &o[1]).n.s, s ? s : 1).s);
        }
        return;
    }
    case LD_RAW: NEED(3); load(d, &o[0], src(d, &o[1], U, 1).s, &o[2]); return;
    case LD_STR: NEED(4); load(d, &o[0], fmt("%s*%uu+%s", src(d, &o[1], U, 1).s, stride(d, &o[3]), src(d, &o[2], U, 1).s).s, &o[3]); return;
    case STORE_RAW: NEED(3); store(d, &o[0], src(d, &o[1], U, 1).s, &o[2]); return;
    case STORE_STR: NEED(4); store(d, &o[0], fmt("%s*%uu+%s", src(d, &o[1], U, 1).s, stride(d, &o[0]), src(d, &o[2], U, 1).s).s, &o[3]); return;
    case LD_UAV: case STORE_UAV: {
        NEED(3);
        SmBind *b = bound(d, SM_UAVTEX, o[op == LD_UAV ? 2 : 0].idx[0]);
        int z[3] = {0}, t = b->type == 3 ? I : b->type == 4 ? U : F;
        Str c = texel(d, &o[1], b->dim, z);
        if (op == LD_UAV)
            result(d, &o[0], &o[2], t, 0, fmt("ut%d.read(%s)", b->slot, c.s).s);
        else
            put(d, "ut%d.write(%s,%s);\n", b->slot, src(d, &o[2], t, 15).s, c.s);
        return;
    }
    case I_ALLOC: case I_CONSUME:
        NEED(2);
        put(d, "{uint e=atomic_fetch_%s_explicit(uc%d,1u,memory_order_relaxed)%s;", op == I_ALLOC ? "add" : "sub", bound(d, SM_COUNTER, o[1].idx[0])->slot, op == I_ALLOC ? "" : "-1u");
        dst(d, &o[0], U, 0, fmt("%s(e)", tname(U, count(o[0].mask))).s);
        put(d, "}\n");
        return;
    case SYNC:
        if (tok >> 11 & 1)
            put(d, "threadgroup_barrier(mem_flags::mem_threadgroup|mem_flags::mem_device|mem_flags::mem_texture);\n");
        else
            put(d, "atomic_thread_fence(mem_flags::mem_threadgroup|mem_flags::mem_device,memory_order_seq_cst);\n");
        return;
    }
    if ((op >= A_AND && op <= A_UMIN) || (op >= I_IADD && op <= I_UMIN)) {
        int im = op >= I_IADD, c = op == A_CMP || op == I_CMP;
        NEED(3 + im + c);
        atomic(d, op, o, nop);
        return;
    }
    fail(d, "instruction %d is not supported", op);
}

#define SM4_EACH(X) X(,) X(2,2) X(3,3) X(4,4)
#define SM4_SAT_DEF(N, M) Q "float" #N " sat(float" #N " x){return fmin(fmax(x,float" #N "(0)),float" #N "(1));}\n"
#define SM4_SAT_DECL(N, M) "float" #N " sat(float" #N " x);\n"
#define SM4_CONV_DEF(N, M)                                                                                                                                      \
    Q "int" #N " toint(float" #N " x){return select(select(int" #N "(clamp(x,-2147483648.0f,2147483520.0f)),int" #N "(0x7fffffff),x>=2147483648.0f),int" #N "(0),isnan(x));}\n" \
    Q "uint" #N " touint(float" #N " x){return select(select(uint" #N "(clamp(x,0.0f,4294967040.0f)),uint" #N "(~0u),x>=4294967296.0f),uint" #N "(0),isnan(x));}\n"             \
    Q "uint" #N " bithi(uint" #N " x){return select(clz(x),uint" #N "(~0u),x==0u);}\n"                                                       \
    Q "uint" #N " bitlo(uint" #N " x){return select(ctz(x),uint" #N "(~0u),x==0u);}\n"                                                       \
    Q "uint" #N " bitshi(uint" #N " x){return bithi(select(x,~x,(x>>31)!=0u));}\n"                                                           \
    Q "uint" #N " ubfe(uint" #N " w,uint" #N " o,uint" #N " s){w&=31u;o&=31u;return select(select(s>>o,(s<<((32u-w-o)&31u))>>((32u-w)&31u),w+o<32u),uint" #N "(0),w==0u);}\n" \
    Q "uint" #N " ibfe(uint" #N " w,uint" #N " o,uint" #N " s){w&=31u;o&=31u;int" #N " i=as_type<int" #N ">(s);return select(select(as_type<uint" #N ">(i>>as_type<int" #N ">(o)),as_type<uint" #N ">(as_type<int" #N ">(s<<((32u-w-o)&31u))>>as_type<int" #N ">((32u-w)&31u)),w+o<32u),uint" #N "(0),w==0u);}\n" \
    Q "uint" #N " bfi(uint" #N " w,uint" #N " o,uint" #N " a,uint" #N " b){w&=31u;o&=31u;uint" #N " m=((uint" #N "(1)<<w)-1u)<<o;return((a<<o)&m)|(b&~m);}\n"
#define SM4_CONV_DECL(N, M)                                                                                                                                     \
    "int" #N " toint(float" #N " x);\n"                                                                                                                         \
    "uint" #N " touint(float" #N " x);\n"                                                                                                                       \
    "uint" #N " bithi(uint" #N " x);\n"                                                                                                                         \
    "uint" #N " bitlo(uint" #N " x);\n"                                                                                                                         \
    "uint" #N " bitshi(uint" #N " x);\n"                                                                                                                        \
    "uint" #N " ubfe(uint" #N " w,uint" #N " o,uint" #N " s);\n"                                                                                                \
    "uint" #N " ibfe(uint" #N " w,uint" #N " o,uint" #N " s);\n"                                                                                                \
    "uint" #N " bfi(uint" #N " w,uint" #N " o,uint" #N " a,uint" #N " b);\n"
#define SM4_HELPERS_DEF                                                                                                                                         \
    Q "float4 bordered(float4 a,float4 b,constant uint*c){return a+(b-a)*float4(as_type<float>(c[0]),as_type<float>(c[1]),as_type<float>(c[2]),as_type<float>(c[3]));}\n" \
    Q "float4 compared(float4 t,float r,uint f){switch(f&15){case 1:return 0;case 2:return float4(r<t);case 3:return float4(r==t);case 4:return float4(r<=t);case 5:return float4(r>t);case 6:return float4(r!=t);case 7:return float4(r>=t);}return 1;}\n" \
    Q "float filtered(float4 t,float r,uint f,float2 p){float4 c=compared(t,r,f);p=fract(p-.5);if(!(f&16))p=step(.5,p);return mix(mix(c.w,c.z,p.x),mix(c.x,c.y,p.x),p.y);}\n" \
    Q "uint4 cbr(constant uint4*c,uint i,uint n){if(i<n/16)return c[i];uint4 v=0;"                                                                              \
    "if(i==n/16)for(uint j=0;j<n%16;j++)v[j/4]|=uint(((constant uchar*)c)[i*16+j])<<(8*(j%4));return v;}\n"                                                    \
    Q "uint tof16(float x){uint h=as_type<uint>(half2(half(x),0));return h-uint(abs(float(half(x)))>abs(x));}\n" /* rounds towards zero */                     \
    Q "uint layer(float x){return uint(max(rint(x),0.0f));}\n"                                                                                                  \
    SM4_EACH(SM4_SAT_DEF)                                                                                                                                       \
    Q "float4 rcpdim(uint4 x){return float4(1.0f/float3(x.xyz),float(x.w));}\n"                                                                                 \
    SM4_EACH(SM4_CONV_DEF)

#define MSL(...) #__VA_ARGS__
#define TESS_POINT_DEF \
    Q "float4 tess_point(thread float*f,uint d,uint part,uint mode,uint idx){" \
    "if(!(part>>3)){struct UV p=corner_(f,d,part,mode,idx);return float4(p.x,p.y,p.z,0.0f);}" \
    "struct Mesh m={nullptr,0,mode,0,0,idx,1,{0,0,0,0},part>>3};tess(&m,f,d,part&7);return float4(m.one.x,m.one.y,m.one.z,0.0f);}\n"

#define Q "static inline "
static const char prelude[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    SM4_HELPERS_DEF
#include "tess.h"
    "\n" TESS_POINT_DEF;
#undef Q
#define Q ""
static const char prelude_lib[] =
    SM4_HELPERS_DEF
#include "tess.h"
    "\n" TESS_POINT_DEF;
#undef Q
#undef MSL
static const char prelude_decl[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "float4 bordered(float4 a,float4 b,constant uint*c);\n"
    "float4 compared(float4 t,float r,uint f);\n"
    "float filtered(float4 t,float r,uint f,float2 p);\n"
    "uint4 cbr(constant uint4*c,uint i,uint n);\n"
    "uint tof16(float x);\n"
    "uint layer(float x);\n"
    SM4_EACH(SM4_SAT_DECL)
    "float4 rcpdim(uint4 x);\n"
    SM4_EACH(SM4_CONV_DECL)
    "float4 tess_point(thread float*f,uint d,uint part,uint mode,uint idx);\n";

const char *sm4_prelude_source(void) { return prelude_lib; }

typedef struct { uint8_t interp, name, used; } SmVar;
typedef struct { u32 reg, mask, name; } SmSys;
static int declares(int op) { return op == HS_DECLS || op == DCL_GS_INSTANCES || op == CUSTOMDATA || (op >= DCL_RESOURCE && op <= DCL_FLAGS) || (op >= DCL_STREAM && op <= DCL_STR); }
static u32 regs(u32 mask) { return 32 - __builtin_clz(mask | 1u); }

static char *sm4_frame(Dec *d, SmInfo *info, SmVar *vi, SmVar *vo, SmSys *insys, SmSys *outsys, int nin, int nout, int dge, int kernel, int stage, u32 *insysmask_out, char *volatile *keep, int dyn) {
    int clips = 0, clipreg[2][2] = {{0}}, nclip = 0;
    /* The function's frame. */
    char *icb = d->s;
    size_t icbn = d->n;
    *keep = icb;
    d->s = malloc(d->cap = 1 << 16), d->n = 0;
    put(d, "%s", dyn ? prelude_decl : prelude);
    put(d, "%.*s", (int)icbn, icb);
    free(icb), *keep = 0;
    if (stage >= SM_GS && stage <= SM_DS) // a register that the stage before does not write is zero
        put(d, "static inline uint4 rec(device const uint4*p,uint i,uint n){return i<n?p[i]:uint4(0);}\n");
    u32 insysmask = 0;
    for (int k = 0; k < nin; k++)
        if (info->stage == SM_PS ? insys[k].name == 1 || insys[k].name == 7 || insys[k].name == 9 || insys[k].name == 10 : 1)
            insysmask |= 1u << insys[k].reg;
    info->sys = insysmask;
    u32 passed = d->l->in; // registers that go on to the pixel shader
    if (!d->l->replay && !kernel && stage == SM_VS) {
        passed |= info->out;
        for (int k = 0; k < nout; k++)
            if (outsys[k].name == 1 && !(d->l->in >> outsys[k].reg & 1))
                passed &= ~(1u << outsys[k].reg);
    }
    if (kernel) {
        put(d, "#define EPILOGUE ");
        if (stage == SM_VS || stage == SM_DS)
            put(d, "for(uint j=0;j<%d;j++)dst[id*%d+j]=o[j];dst[id*%d+%d]=uint4(primid);", info->record-1, info->record, info->record, info->record-1);
        put(d, "return;\nkernel void main0(uint id [[thread_position_in_grid]],device const uint4*vin [[buffer(25)]],"
            "device uint4*dst [[buffer(26)]],constant uint*a [[buffer(27)]],device uint4*cp [[buffer(28)]],"
            "device uint4*pc [[buffer(29)]],device const uint*args [[buffer(30)]]");
    } else if (stage == SM_VS || d->l->replay) {
        put(d, "struct In{\n");
        for (int k = 0; k < 32; k++)
            if (vi[k].used && !(insysmask >> k & 1) && d->l->intype[k])
                put(d, "%s4 v%d [[attribute(%d)]];\n", elem(d->l->intype[k]), k, k);
        put(d, "};\nstruct Out{float4 pos [[position]];\n");
        if (d->l->replay) put(d, "uint pid [[user(sfpid)]];\n");
        if (d->l->points)
            put(d, "float psize [[point_size]];\n");
        for (int k = 0; k < nout; k++)
            if (outsys[k].name == 2) {
                if (nclip < 2)
                    clipreg[nclip][0] = outsys[k].reg, clipreg[nclip++][1] = outsys[k].mask, clips += count(outsys[k].mask);
            } else if (outsys[k].name == 4)
                put(d, "uint layer [[render_target_array_index]];\n");
            else if (outsys[k].name == 5)
                put(d, "uint viewport [[viewport_array_index]];\n");
        if (clips)
            put(d, "float clip [[clip_distance]][%d];\n", clips);
        for (int k = 0; k < 32; k++)
            if (passed >> k & 1)
                put(d, "%s u%d [[user(u%d)]];\n", d->l->flat >> k & 1 ? "uint4" : "float4", k, k);
        put(d, "};\n#define EPILOGUE Out q;q.pos=float4(0,0,0,1);");
        if (d->l->points)
            put(d, "q.psize=1;");
        for (int k = 0; k < nout; k++)
            if (outsys[k].name == 1)
                put(d, "q.pos=as_type<float4>(o[%d]);", outsys[k].reg);
            else if (outsys[k].name == 4 || outsys[k].name == 5)
                put(d, "q.%s=%so[%d].%c%s;", outsys[k].name == 4 ? "layer" : "viewport", d->l->replay ? "min(" : "",
                    outsys[k].reg, xyzw[__builtin_ctz(outsys[k].mask | 8)], !d->l->replay ? "" : outsys[k].name == 4 ? ",limits.x)" : ",limits.y)");
        for (int k = 0, c = 0; k < nclip; k++)
            for (int j = 0; j < 4; j++)
                if (clipreg[k][1] >> j & 1)
                    put(d, "q.clip[%d]=as_type<float>(o[%d].%c);", c++, clipreg[k][0], xyzw[j]);
        for (int k = 0; k < 32; k++)
            if (passed >> k & 1)
                put(d, d->l->flat >> k & 1 ? "q.u%d=o[%d];" : "q.u%d=as_type<float4>(o[%d]);", k, k);
        if (d->l->replay) {
            int viewport = 0;
            for (int k = 0; k < nout; k++) viewport |= outsys[k].name == 5;
            if (d->l->replay == 1) {
                put(d, "q.pid=b[id*%d+%d].x;float4 vp=view[%s];"
                    "if(q.pos.w>0&&all(abs(q.pos.xy)<q.pos.w*16.0f)){float2 p=q.pos.xy/q.pos.w*vp.zw+vp.xy;"
                    "q.pos.xy=(rint(p*256.0f)/256.0f-vp.xy)/vp.zw*q.pos.w;}return q;\n"
                    "vertex Out main0(device const uint4*b [[buffer(0)]],constant uint2&limits [[buffer(1)]],"
                    "constant float4*view [[buffer(2)]],uint id [[vertex_id]]){uint4 o[32]={};"
                    "for(uint j=0;j<%d;j++)o[j]=b[id*%d+j];EPILOGUE}\n", info->record, info->record-1,
                    viewport ? "q.viewport" : "0", info->record-1, info->record);
                char *r = d->s;
                free(d);
                return r;
            }
            put(d, "q.pid=primid;float4 vp=view[%s];"
                "if(q.pos.w>0&&all(abs(q.pos.xy)<q.pos.w*16.0f)){float2 p=q.pos.xy/q.pos.w*vp.zw+vp.xy;"
                "q.pos.xy=(rint(p*256.0f)/256.0f-vp.xy)/vp.zw*q.pos.w;}return q;\n"
                "vertex Out main0(uint id [[vertex_id]],constant uint2&limits [[buffer(25)]],"
                "constant float4*view [[buffer(26)]],constant uint*a [[buffer(27)]],"
                "device const uint4*cp [[buffer(28)]],device const uint4*pc [[buffer(29)]],"
                "device const uint*args [[buffer(30)]]", viewport ? "q.viewport" : "0");
        } else
            put(d, "return q;\nvertex Out main0(In in [[stage_in]],uint vid [[vertex_id]],uint vbase [[base_vertex]],uint iid [[instance_id]],uint ibase [[base_instance]]");
    } else if (info->stage == SM_PS) {
        static const char *ip[] = {"", ",flat", ",center_perspective", ",centroid_perspective", ",center_no_perspective", ",centroid_no_perspective", ",sample_perspective", ",sample_no_perspective"};
        u32 any = d->l->primitive;
        put(d, "struct In{\n");
        if (any) put(d, "uint pid [[user(sfpid),flat]];\n");
        for (int k = 0; k < 32; k++)
            if (vi[k].used && !(insysmask >> k & 1))
                put(d, "%s u%d [[user(u%d)%s]];\n", vi[k].interp == 1 ? "uint4" : "float4", k, k, ip[vi[k].interp & 7]), any = 1;
        put(d, "};\n");
        int outs = 0;
        put(d, "struct Out{\n");
        for (int k = 0; k < 8; k++)
            if (vo[k].used && d->l->rt[k])
                put(d, "%s4 c%d [[color(%d)%s]];\n", elem(d->l->rt[k]), k, d->l->dual ? 0 : k, !d->l->dual ? "" : k ? ",index(1)" : ",index(0)"), outs = 1;
        if (info->depth)
            put(d, "float depth [[depth(%s)]];\n", dge == 1 ? "greater" : dge == 2 ? "less" : "any"), outs = 1;
        if (info->coverage)
            put(d, "uint cov [[sample_mask]];\n"), outs = 1;
        put(d, "};\n#define EPILOGUE %s", outs ? "Out q;" : "return;");
        for (int k = 0; k < 8; k++)
            if (vo[k].used && d->l->rt[k])
                put(d, "q.c%d=as_type<%s4>(o[%d]);", k, elem(d->l->rt[k]), k);
        if (outs)
            put(d, "%s%sreturn q;", info->depth ? "q.depth=as_type<float>(odepth.x);" : "", info->coverage ? "q.cov=ocov.x;" : "");
        put(d, "\nfragment %s main0(%sfloat4 fragpos [[position]],bool front [[front_facing]],uint primid [[primitive_id]],uint sampleid_ [[sample_mask]]", outs ? "Out" : "void", any ? "In in [[stage_in]]," : "");
        for (int k = 0; k < nin; k++)
            if (insys[k].name == 10) {
                put(d, ",uint sampleid [[sample_id]]");
                break;
            }
    } else
        put(d, "#define EPILOGUE return;\nkernel void main0(uint3 tid [[thread_position_in_grid]],uint3 gid [[threadgroup_position_in_grid]],uint3 tig [[thread_position_in_threadgroup]],uint tigf [[thread_index_in_threadgroup]]");
    *insysmask_out = insysmask;
    return 0;
}

static char *sm4_instrs(Dec *d, const u32 *code, const u32 *end, SmInfo *info, int stage, const SmSys *outsys, int nout, int phase) {
    /* The instructions. */
    for (const u32 *p = code + 2; p < end;) {
        int op = *p & 0x7ff, off[3] = {0}, n = 0;
        u32 len = op == CUSTOMDATA ? p[1] : *p >> 24 & 127, tok = *p;
        const u32 *e = p + len;
        Op o[8];
        d->p = p + 1, d->nrel = 0, d->epi = 0;
        p = e;
        if (op == HS_CP || op == HS_FORK || op == HS_JOIN) {
            if (stage != SM_HS || d->depth)
                fail(d, "phase outside hull");
            if (phase) put(d, "}\n");
            put(d, "if(a[3]==%du){device uint4*o=%s;\n", phase++, op == HS_CP ? "cp+instance*cpn" : "pc");
            continue;
        }
        if (declares(op))
            continue;
        for (u32 x = tok; x >> 31;) {
            x = next(d, e);
            if ((x & 63) == 1)
                for (int k = 0; k < 3; k++)
                    off[k] = (int)(x << (19 - 4 * k)) >> 28;
        }
        while (d->p < e && n < 8)
            operand(d, e, &o[n++], 0);
        if (d->depth > 64)
            fail(d, "blocks nest too deeply");
        memset(o + n, 0, (8 - n) * sizeof *o);
        if (op == CUT || op == EMIT || op == EMITTHENCUT || (op >= EMIT_S && op <= EMITCUT_S)) {
            if (stage != SM_GS) fail(d, "emit outside geometry");
            int target = op >= EMIT_S ? o[0].idx[0] : 0;
            if ((u32)target > 3) fail(d, "stream index");
            if (op != CUT && op != CUT_S) {
                put(d, "if(emitted<%uu){for(uint j=0;j<%d;j++)dst[emitted*%d+j]=o[j];uint pid=primid;", info->maxout, info->record-1, info->record);
                for (int j = 0; j < nout; j++)
                    if (outsys[j].name == 7 && outsys[j].mask)
                        put(d, "pid=o[%u].%c;", outsys[j].reg, xyzw[__builtin_ctz(outsys[j].mask)]);
                put(d, "dst[emitted*%d+%d]=uint4(pid,++strip[%d],%d,0);emitted++;}\n", info->record, info->record-1, target, target);
            }
            if (op != EMIT && op != EMIT_S) put(d, "strip[%d]=0;\n", target);
        } else
            instruction(d, op, tok, o, n, off);
    }
    if (d->depth)
        fail(d, "a block never ends");
    if (phase) put(d, "}\n");
    put(d, "EPILOGUE\n}\n");
    char *r = d->s;
    free(d);
    return r;
}

char *sm4_msl_dyn(const u32 *code, u32 words, const SmSig *sig, int nsig, const SmLink *l, SmInfo *info, char err[160], int dyn) {
    static const SmLink none;
    Dec *d = calloc(1, sizeof *d);
    SmVar vi[32] = {0}, vo[32] = {0};
    SmSys insys[16], outsys[16];
    int nin = 0, nout = 0, dge = 0, stream = 0;
    char *volatile keep = 0;
    d->err = err, d->in = info, d->l = l ? l : &none, *err = 0;
    d->s = malloc(d->cap = 1 << 16);
    memset(info, 0, sizeof *info);
    info->sizes = -1;
    if (setjmp(d->jb)) {
        free(d->s), free(d), free(keep);
        return 0;
    }
    if (words < 2)
        fail(d, "cut short");
    info->stage = code[0] >> 16;
    info->instances = 1;
    if (info->stage > SM_CS)
        fail(d, "shader stage %d is not supported", info->stage);
    const u32 *end = code + (code[1] < words ? code[1] : words);

    /* Which textures are compared; then the declarations. */
    for (int pass = 0; pass < 2; pass++, d->patch = 0)
        for (const u32 *p = code + 2; p < end;) {
            int op = *p & 0x7ff;
            u32 n = op == CUSTOMDATA ? (p + 1 < end ? p[1] : 0) : *p >> 24 & 127;
            if (!n || n > (size_t)(end - p))
                fail(d, "instruction length at word %d", (int)(p - code));
            const u32 *e = p + n, tok = *p;
            d->p = p + 1, d->nrel = 0;
            p = e;
            if (op == CUSTOMDATA) {
                if (n < 2) fail(d, "custom data length");
                if (pass && tok >> 11 == 3) { // an immediate constant buffer
                    u32 m = (n - 2) / 4;
                    if (!m)
                        continue;
                    put(d, "constant uint icb_n=%u;constant uint4 icb[%u]={", m, m);
                    for (u32 k = 0; k < m; k++)
                        put(d, "uint4(%u,%u,%u,%u),", d->p[1 + k * 4], d->p[2 + k * 4], d->p[3 + k * 4], d->p[4 + k * 4]);
                    put(d, "};\n");
                }
                continue;
            }
            for (u32 x = tok; x >> 31;)
                x = next(d, e);
            if (op == HS_CP || op == HS_FORK || op == HS_JOIN)
                d->patch = op != HS_CP;
            if (!pass) {
                const u32 *args = d->p;
                Op any;
                for (int k = 0; k < 8 && d->p < e && !declares(op); k++)
                    operand(d, e, &any, 0);
                d->p = args, d->nrel = 0;
                if (op == SAMPLE_C || op == SAMPLE_C_LZ || op == GATHER4_C || op == GATHER4_PO_C) {
                    Op o;
                    for (int k = 0; k < (op == GATHER4_PO_C ? 4 : 3); k++)
                        operand(d, e, &o, 0);
                    if (o.type == T_RES)
                        d->cmp[o.idx[0] & 127] = 1;
                }
                if (op == I_ALLOC || op == I_CONSUME) {
                    Op o;
                    operand(d, e, &o, 0), operand(d, e, &o, 0);
                    d->cnt[o.idx[0] & 127] = 1;
                }
                if (op == DCL_TEMPS)
                    declare(d, op, tok, e);
                continue;
            }
            if (op == DCL_STREAM) {
                Op o;
                operand(d, e, &o, 0);
                stream = o.idx[0];
                if ((u32)stream > 3) fail(d, "stream index");
                continue;
            }
            if (op >= DCL_INPUT && op <= DCL_OUTPUT_SIV) {
                Op o;
                operand(d, e, &o, 0);
                if (o.type != T_IN && o.type != T_OUT) {
                    dge = o.type == T_DGE ? 1 : o.type == T_DLE ? 2 : dge;
                    info->depth |= o.type == T_DEPTH || o.type == T_DGE || o.type == T_DLE;
                    info->coverage |= o.type == T_COV;
                    continue;
                }
                u32 rg = o.idx[o.nidx == 2], nm = op == DCL_INPUT_SGV || op == DCL_INPUT_SIV || op == DCL_INPUT_PS_SGV || op == DCL_INPUT_PS_SIV || op == DCL_OUTPUT_SGV || op == DCL_OUTPUT_SIV ? next(d, e) & 0xffff : 0;
                if (rg > 31)
                    fail(d, "register %u", rg);
                if (o.type == T_IN) {
                    vi[rg].used |= o.mask;
                    if (op >= DCL_INPUT_PS && op <= DCL_INPUT_PS_SIV)
                        vi[rg].interp = tok >> 11 & 15;
                    if (nm && nin < 16)
                        insys[nin].reg = rg, insys[nin].mask = o.mask, insys[nin++].name = nm;
                } else {
                    if (info->stage == SM_HS && nm >= 11 && nm <= 22 && o.mask) {
                        int k = nm <= 16 ? nm - 11 : nm <= 20 ? nm - 17 : 22 - nm;
                        info->factor[k] = rg * 4 + __builtin_ctz(o.mask);
                    }
                    vo[rg].used |= o.mask;
                    if (nm && nout < 16 && stream == d->l->stream)
                        outsys[nout].reg = rg, outsys[nout].mask = o.mask, outsys[nout++].name = nm;
                }
            } else if (op == DCL_INDEXABLE) {
                u32 r = next(d, e), m = next(d, e);
                if (r > 255 || !m || m > 4096)
                    fail(d, "x%u[%u]", r, m);
                snprintf(d->tgdecl + strlen(d->tgdecl), strlen(d->tgdecl) < 3900 ? 100 : 0, "const uint x%u_n=%u;uint4 x%u[%u]={};\n", r, m, r, m);
            } else
                declare(d, op, tok, e);
        }
    for (int k = 0; k < 32; k++)
        info->in |= (u32)!!vi[k].used << k, info->out |= (u32)!!vo[k].used << k, info->flat |= (u32)(vi[k].interp == 1) << k;
    for (int k = 0; k < nsig && nsig; k++) // a system value that only the signature names
        if ((info->stage == SM_VS || d->l->replay) && sig[k].sysval && sig[k].sysval < 6 && sig[k].reg < 32 && nout < 16) {
            int have = 0;
            for (int j = 0; j < nout; j++)
                have |= outsys[j].reg == sig[k].reg && outsys[j].mask & sig[k].mask;
            if (!have)
                outsys[nout].reg = sig[k].reg, outsys[nout].mask = sig[k].mask & 15, outsys[nout++].name = sig[k].sysval;
        }
    if (d->nbuf || d->nsamp) info->sizes = d->nbuf;
    for (int k = 0, n = d->nsamp; k < 16; k++)
        if (d->white[k] && ++n > 16)
            fail(d, "too many samplers");
    if (d->nbuf >= 31) fail(d, "too many buffer bindings");

    int stage = info->stage, phase = 0;
    const char *full = getenv("TESS_FULL"); // for comparison: all 32 registers, except where this was never so
    if (full && atoi(full))
        d->io[0] = d->io[1] = d->io[2] = ~0u;
    for (int k = 0; k < 6; k++) // read even if never written
        d->io[2] |= 1u << info->factor[k] / 4;
    info->inputs = regs(d->io[0]) + 1, info->record = regs(stage == SM_DS || stage == SM_GS ? info->out : d->io[1]) + 1, info->patch = regs(d->io[2]);
    int kernel = d->l->pull || (stage >= SM_GS && stage <= SM_DS && !d->l->replay);
    if (d->l->replay == 2 && stage != SM_DS)
        fail(d, "domain replay");
    if ((kernel || d->l->replay == 2) && (d->nbuf > 25 || info->sizes >= 25 || d->nsamp > 16))
        fail(d, "stage bindings");
    if (stage == SM_GS && (info->instances - 1 >= 32 || info->maxout - 1 >= 1024))
        fail(d, "geometry limits");
    if (stage == SM_HS && (info->icp - 1 >= 32 || info->ocp - 1 >= 32 || !info->phases ||
        (info->control && info->phase[0] != info->ocp)))
        fail(d, "patch size");

    if (stage == SM_DS && info->icp - 1 >= 32) fail(d, "domain inputs");

    u32 insysmask = 0;
    char *fr = sm4_frame(d, info, vi, vo, insys, outsys, nin, nout, dge, kernel, stage, &insysmask, &keep, dyn);
    if (fr)
        return fr;
    for (int k = 0; k < info->nbind; k++) {
        SmBind *b = &info->bind[k];
        put(d, ",\n");
        switch (b->kind) {
        case SM_CB: put(d, "constant uint4*cb%d [[buffer(%d)]]", b->slot, b->metal); break;
        case SM_TEX: tex_decl(d, b, ""); break;
        case SM_UAVTEX: tex_decl(d, b, ",access::read_write"); break;
        case SM_SAMP: put(d, "sampler s%d [[sampler(%d)]]", b->slot, b->metal); break;
        case SM_SRVBUF: put(d, "device const uint*tb%d [[buffer(%d)]]", b->slot, b->metal); break;
        case SM_UAVBUF: put(d, "device uint*ub%d [[buffer(%d)]]", b->slot, b->metal); break;
        case SM_COUNTER: put(d, "device atomic_uint*uc%d [[buffer(%d)]]", b->slot, b->metal); break;
        }
    }
    for (int k = 0; k < 16; k++)
        if (d->white[k])
            put(d, ",\nsampler w%d [[sampler(%d)]]", k, d->white[k] - 1);
    if (info->sizes >= 0)
        put(d, ",\nconstant uint*sizes [[buffer(%d)]]", info->sizes);
    put(d, "){\n%suint4 r[%u]={},v[32]={},o[32]={},odepth=0,ocov=~0u;\n(void)r;(void)v;(void)o;(void)odepth;(void)ocov;\n", d->tgdecl, d->ntemp ? d->ntemp : 1);
    if (kernel) {
        put(d, "uint width_=a[0],primid=a[1],instance=a[2];\n");
        if (stage == SM_VS)
            put(d, "vin+=id*%d;uint vid=vin[%d].x,iid=vin[%d].y,vbase=0,ibase=0;for(uint j=0;j<%d;j++)v[j]=vin[j];\n", info->inputs, info->inputs-1, info->inputs-1, info->inputs-1);
        if (stage == SM_HS)
            put(d, "instance=id%%a[2];id/=a[2];primid=uint((ulong(a[1])+id)%%a[4]);uint pitch=a[5],cpn=a[6],pcn=%d;vin+=id*width_*pitch;cp+=id*%uu*cpn;pc+=id*pcn;\n", info->patch, info->ocp);
        if (stage == SM_DS)
            put(d, "if(id>=args[0])return;uint4 location=vin[id];float tag=as_type<float>(location.w);if(!(tag>=0&&tag<float(a[5])))return;uint patch_=uint(tag);"
                "location.w=0;primid=uint((ulong(a[1])+patch_)%%a[4]);uint cpn=a[3],pcn=a[6];cp+=patch_*width_*cpn;pc+=patch_*pcn;\n");
        if (stage == SM_GS)
            put(d, "uint p=(id+a[3])/%uu,pitch=a[5];instance=(id+a[3])%%%uu;dst+=id*%uu;"
                "for(uint j=0;j<%uu;j++)dst[j*%d+%d]=0;if(p>=args[0]/width_)return;"
                "vin+=p*width_*pitch;primid=a[2]!=0?vin[pitch-1].x:a[6]+uint((ulong(primid)+p)%%a[4]);uint emitted=0,strip[4]={};\n",
                info->instances, info->instances, info->maxout*info->record, info->maxout, info->record, info->record-1);
    } else if (d->l->replay == 2) {
        put(d, "uint width_=a[9],primid=0,instance=0;(void)width_;(void)instance;"
            "uint lo_=0,hi_=a[12];while(lo_+1u<hi_){uint mid_=(lo_+hi_)>>1;if(args[8u+mid_]<=id)lo_=mid_;else hi_=mid_;}"
            "uint patch_=lo_,local_=id-args[8u+patch_];primid=uint((ulong(a[10])+patch_)%%a[11]);"
            "uint cpn=a[13],pcn=a[14];cp+=patch_*width_*cpn;pc+=patch_*pcn;"
            "device const float*pcf=(device const float*)pc;"
            "float f_[6];for(uint j_=0;j_<6;j_++)f_[j_]=pcf[a[3+j_]];"
            "uint4 location=as_type<uint4>(tess_point(f_,a[0],a[1],a[2],local_));(void)location;\n");
    } else if (d->l->primitive)
        put(d, "primid=in.pid;\n");
    for (int k = 0; k < 32; k++)
        if (vi[k].used && !(insysmask >> k & 1)) {
            if (!kernel && info->stage == SM_VS && d->l->intype[k])
                put(d, "v[%d]=as_type<uint4>(in.v%d);\n", k, k);
            else if (info->stage == SM_PS)
                put(d, "v[%d]=as_type<uint4>(in.u%d);\n", k, k);
        }
    if (info->stage == SM_PS)
        put(d, "uint incov=sampleid_;(void)incov;\n");
    for (int k = 0; k < nin; k++) {
        const char *e = 0;
        if (info->stage == SM_VS)
            e = insys[k].name == 6 ? "uint4(vid-vbase)" : insys[k].name == 8 ? "uint4(iid-ibase)" : 0;
        else if (info->stage == SM_PS)
            e = insys[k].name == 1 ? "as_type<uint4>(float4(fragpos.xyz,1.0f/fragpos.w))" : insys[k].name == 9 ? "uint4(front?~0u:0u)" : insys[k].name == 7 ? "uint4(primid)" : insys[k].name == 10 ? "uint4(sampleid)" : 0;
        if (!e)
            continue;
        char w[5] = {0};
        for (int i = 0, j = 0; i < 4; i++)
            if (insys[k].mask >> i & 1)
                w[j++] = xyzw[i];
        if (*w)
            put(d, "v[%d].%s=(%s).%s;\n", insys[k].reg, w, e, w);
    }

    return sm4_instrs(d, code, end, info, stage, outsys, nout, phase);
}

char *sm4_msl(const u32 *code, u32 words, const SmSig *sig, int nsig, const SmLink *l, SmInfo *info, char err[160]) {
    return sm4_msl_dyn(code, words, sig, nsig, l, info, err, 0);
}
