// SPDX-License-Identifier: GPL-3.0-only
// The user's half for Direct3D 9, part of sfum.c. Its states are kept here; what a draw needs of them goes to the Mac as an Sf9Shadow (sm3.h),
// and as the blend, depth, raster and sampler objects that Direct3D 11 has. Textures and buffers that a program can lock have a copy here.
#include <d3d9caps.h>
#include "../src/sm3.h"

typedef struct { // contents of one
    const void *mem;           // SYSTEMMEM: the runtime's
    sf32 pitch, slice, w, h, d;
    int newer;                 // the GPU's are newer than ours
    D3DDDI_LOCKFLAGS how;
    sf32 lo, n;                // the range locked
    int locked;
} Sub;
typedef struct { View v; sf32 sub, srgb; } Target;
typedef struct {
    HANDLE rt;
    D3DDDI_RESOURCEFLAGS f;
    sf32 fmt, n, levels, parts, flags; // levels: those that the runtime numbers; flags: for the views
    int sys, depth, opened, kernel;
    Sub *sub;
    View srv[2];
    Target *t;
    sf32 nt, capt;
    Res r[1];                  // one, or one for each buffer of a swap chain
} R9;
typedef struct { sf32 id; int major; } Sh9;
typedef struct { sf32 n; D3DDDIVERTEXELEMENT e[16]; int pre, psize; } Decl9;
typedef struct { sf32 hash, id, n, w[112]; } Obj9;
typedef struct { Query q; D3DDDIQUERYTYPE type; int issued; } Q9;
enum { OBJS = 1024, RING = 4 << 20 };
typedef struct {
    Dev d;                     // first
    sf32 rs[256], ss[20][40];
    R9 *tex[20], *rt[4], *z, *vb[16], *ib;
    sf32 rtsub[4], vboff[16], stride[16], freq[16], ibsize;
    const void *um[16], *uib;
    sf32 uibsize;
    Sh9 *vs, *ps;
    Decl9 *decl;
    D3DDDIARG_VIEWPORTINFO vp;
    D3DDDIARG_ZRANGE zr;
    RECT sc;
    int wfog;
    float world[256][16];      // of which 4 go to the Mac
    D3DDDI_LIGHT light[64];
    unsigned char lit[64];
    Sf9Shadow want, have;
    int sent, dirty;           // sent: have is what the Mac has
    sf32 nobj, lastobj[8], lasttex[2][16], lastsamp[2][16], lastt[5], lastvp[7], lastsc[5], topo;
    Obj9 obj[OBJS];
    Res ring;
    sf32 ringpos, fan;         // fan: triangles in the buffer of indices for fans
    Res fans;
} Dev9;
#define D9(h) ((Dev9 *)(h))
enum { STATES = 1, TARGETS = 2, TEXTURES = 4, INPUTS = 8, VIEWPORT = 16, EVERYTHING = 31 };

/* ---- formats ---- */
typedef struct { sf32 f9, dx, srgb, swz, ops; } Fmt9; // swz: see SFC_VIEW
enum {
    O_TEX = FORMATOP_TEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_OFFSCREENPLAIN | FORMATOP_VERTEXTEXTURE,
    O_WIDE = FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET | FORMATOP_AUTOGENMIPMAP, // the runtime refuses those without alpha that have more
    O_RT = O_WIDE | FORMATOP_MEMBEROFGROUP_ARGB | FORMATOP_CONVERT_TO_ARGB,
    O_S = FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE, O_Z = FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH | FORMATOP_TEXTURE,
    O_BC = FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_OFFSCREENPLAIN
};
#define SWZ(r, g, b, a) (((r) | (g) << 3 | (b) << 6 | (a) << 9) << 8)
#ifdef SF_WIN7 // Windows 7 asks for render targets that differ from the display format only in alpha
#define W7_UPA FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET
#else
#define W7_UPA 0
#endif
static const Fmt9 formats9[] = {
    {D3DDDIFMT_X8R8G8B8, 88, 93, SWZ(0, 0, 0, 6), O_TEX | O_RT | O_S | FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION | W7_UPA},
    {D3DDDIFMT_A8R8G8B8, 87, 91, 0, O_TEX | O_RT | O_S},
    {D3DDDIFMT_A8B8G8R8, 28, 29, 0, O_TEX | O_RT | O_S | W7_UPA},
    {D3DDDIFMT_X8B8G8R8, 28, 29, SWZ(0, 0, 0, 6), O_TEX | O_RT | O_S | W7_UPA},
    {D3DDDIFMT_R5G6B5, 85, 0, 0, O_TEX | O_RT},
    {D3DDDIFMT_A1R5G5B5, 86, 0, 0, O_TEX | O_RT | W7_UPA},
    {D3DDDIFMT_X1R5G5B5, 86, 0, SWZ(0, 0, 0, 6), O_TEX | O_RT | W7_UPA},
    {D3DDDIFMT_A4R4G4B4, 115, 0, 0, O_TEX},
    {D3DDDIFMT_X4R4G4B4, 115, 0, SWZ(0, 0, 0, 6), O_TEX},
    {D3DDDIFMT_A2B10G10R10, 24, 0, 0, O_TEX | O_RT},
    {D3DDDIFMT_A16B16G16R16, 11, 0, 0, O_TEX | O_WIDE},
    {D3DDDIFMT_G16R16, 35, 0, SWZ(0, 0, 6, 6), O_TEX | O_WIDE},
    {D3DDDIFMT_R16F, 54, 0, SWZ(0, 6, 6, 6), O_TEX | O_WIDE},
    {D3DDDIFMT_G16R16F, 34, 0, SWZ(0, 0, 6, 6), O_TEX | O_WIDE},
    {D3DDDIFMT_A16B16G16R16F, 10, 0, 0, O_TEX | O_WIDE},
    {D3DDDIFMT_R32F, 41, 0, SWZ(0, 6, 6, 6), O_TEX | O_WIDE},
    {D3DDDIFMT_G32R32F, 16, 0, SWZ(0, 0, 6, 6), O_TEX | O_WIDE},
    {D3DDDIFMT_A32B32G32R32F, 2, 0, 0, O_TEX | O_WIDE},
    {D3DDDIFMT_A8, 65, 0, SWZ(5, 5, 5, 0), O_TEX},
    {D3DDDIFMT_L8, 61, 0, SWZ(1, 1, 1, 6), O_TEX},
    {D3DDDIFMT_A8L8, 49, 0, SWZ(1, 1, 1, 2), O_TEX},
    {D3DDDIFMT_L16, 56, 0, SWZ(1, 1, 1, 6), O_TEX},
    {D3DDDIFMT_V8U8, 51, 0, SWZ(0, 0, 6, 6), O_TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_Q8W8V8U8, 31, 0, 0, O_TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_V16U16, 37, 0, SWZ(0, 0, 6, 6), O_TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_Q16W16V16U16, 13, 0, 0, O_TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_DXT1, 71, 72, 0, O_BC | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT2, 74, 75, 0, O_BC | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT3, 74, 75, 0, O_BC | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT4, 77, 78, 0, O_BC | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT5, 77, 78, 0, O_BC | FORMATOP_SRGBREAD},
    {MAKEFOURCC('A', 'T', 'I', '1'), 80, 0, SWZ(1, 1, 1, 6), O_BC | FORMATOP_PIXELSIZE},
    {MAKEFOURCC('A', 'T', 'I', '2'), 83, 0, SWZ(2, 1, 6, 6), O_BC | FORMATOP_PIXELSIZE},
    {D3DDDIFMT_D24S8, 45, 0, 0, O_Z},
    {D3DDDIFMT_D24X8, 45, 0, 0, O_Z},
    {D3DDDIFMT_D16, 55, 0, 0, O_Z},
    {MAKEFOURCC('I', 'N', 'T', 'Z'), 45, 0, SWZ(1, 1, 1, 1), O_Z},
    {MAKEFOURCC('N', 'U', 'L', 'L'), 87, 0, 0, FORMATOP_TEXTURE | FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET},
};
enum { NFMT = sizeof formats9 / sizeof *formats9 };
static const Fmt9 *format9(sf32 f) {
    for (int i = 0; i < NFMT; i++)
        if (formats9[i].f9 == f)
            return &formats9[i];
    return 0;
}
static sf32 f2u(float f) { return bits(f); }
static float u2f(sf32 u) {
    union { sf32 u; float f; } x = {u};
    return x.f;
}
static void rgba(sf32 c, float *f) {
    for (int k = 0; k < 4; k++)
        f[k] = (c >> (k == 3 ? 24 : 16 - 8 * k) & 255) / 255.f;
}

/* ---- resources ---- */
static int allocate9(Dev *v, R9 *x, const D3DDDIARG_CREATERESOURCE *a) { // of the kernel: what other programs or the screen see
    static const sf32 most = 16;
    SfAlloc s[16];
    D3DDDI_ALLOCATIONINFO i[16];
    D3DDDICB_ALLOCATE c = {0};
    if (x->parts > most)
        return 0;
    memset(s, 0, sizeof s), memset(i, 0, sizeof i);
    for (sf32 k = 0; k < x->parts; k++) {
        unsigned p = 0, q;
        s[k].magic = SF_MAGIC, s[k].kind = SFK_TEXTURE, s[k].d = x->r[k].d;
        s[k].flags = (a->Flags.Primary ? SFA_PRIMARY : 0) | (a->Flags.SharedResource ? SFA_SHARED : 0);
        sf_layout(&x->r[k].d, 0, &p, &q);
        s[k].pitch = p, s[k].size = total(&x->r[k].d);
        i[k].pPrivateDriverData = &s[k], i[k].PrivateDriverDataSize = sizeof *s;
        if (a->Flags.Primary)
            i[k].Flags.Primary = 1, i[k].VidPnSourceId = a->VidPnSourceId;
    }
    c.hResource = x->rt, c.NumAllocations = x->parts, c.pAllocationInfo = i;
    HRESULT e = v->cb.pfnAllocateCb(v->rt.handle, &c);
    if (e < 0) {
        say(v, "sfum9: allocation %x, %dx%d format %d\n", e, x->r[0].d.width, x->r[0].d.height, x->fmt);
        return 0;
    }
    for (sf32 k = 0; k < x->parts; k++)
        x->r[k].alloc = i[k].hAllocation, v->nalloc++;
    x->kernel = 1;
    return 1;
}
static Res *part(R9 *x, sf32 sub, sf32 *at) { // where a subresource of the runtime's is
    if (x->parts > 1) {
        *at = 0;
        return &x->r[sub < x->parts ? sub : 0];
    }
    *at = x->r[0].d.dim == 1 ? 0 : sub / x->levels * x->r[0].d.mips + sub % x->levels;
    return &x->r[0];
}
static void free9(R9 *x) {
    for (sf32 k = 0; k < x->parts; k++)
        put(x->r[k].mem), put(x->r[k].sent);
    put(x->sub), put(x->t), put(x);
}
static R9 *new9(sf32 parts, sf32 subs) {
    R9 *x = get(sizeof *x + (parts - 1) * sizeof(Res));
    if (!x)
        return 0;
    x->parts = parts, x->n = subs, x->levels = 1;
    if (!(x->sub = get(subs * sizeof(Sub)))) {
        put(x);
        return 0;
    }
    return x;
}
static int copies(R9 *x, Res *r) { // what a program locks
    if (r->mem)
        return 1;
    r->mem = get(r->size + 264), r->sent = r->d.dim == 1 && r->size <= 2048 ? 0 : get(r->size + 264);
    if (r->mem && (r->sent || (r->d.dim == 1 && r->size <= 2048)))
        return 1;
    put(r->mem), put(r->sent);
    r->mem = r->sent = 0;
    return 0;
}
static HRESULT APIENTRY create_resource9(HANDLE h, D3DDDIARG_CREATERESOURCE *a) {
    Dev *v = &D9(h)->d;
    if (!a->SurfCount || a->SurfCount > 4096 || !a->pSurfList)
        return E_INVALIDARG;
    int buffer = a->Flags.VertexBuffer || a->Flags.IndexBuffer || a->Format == D3DDDIFMT_VERTEXDATA || a->Format == D3DDDIFMT_INDEX16 || a->Format == D3DDDIFMT_INDEX32;
    int chain = !buffer && !a->Flags.Texture && !a->Flags.CubeMap && !a->Flags.Volume;
    const Fmt9 *f = buffer ? 0 : format9(a->Format);
    say(v, "sfum9: resource %dx%d format %d flags %x", a->pSurfList[0].Width, a->pSurfList[0].Height, a->Format, a->Flags.Value);
    say(v, " pool %d, %d surfaces, %d levels, samples %d\n", a->Pool, a->SurfCount, a->MipLevels, a->MultisampleType);
    R9 *x = new9(chain ? a->SurfCount : 1, a->SurfCount);
    if (!x)
        return E_OUTOFMEMORY;
    x->rt = a->hResource, x->f = a->Flags, x->fmt = a->Format, x->sys = a->Pool == D3DDDIPOOL_SYSTEMMEM;
    x->levels = chain || buffer || !a->MipLevels || a->MipLevels > a->SurfCount ? 1 : a->MipLevels;
    for (sf32 i = 0; i < a->SurfCount; i++) {
        const D3DDDI_SURFACEINFO *s = &a->pSurfList[i];
        x->sub[i] = (Sub){.mem = s->pSysMem, .pitch = s->SysMemPitch, .slice = s->SysMemSlicePitch, .w = s->Width, .h = s->Height ? s->Height : 1, .d = s->Depth ? s->Depth : 1};
    }
    if (!buffer && !f && !x->sys) {
        say(v, "sfum9: format %x is not known\n", a->Format);
        free9(x);
        return E_INVALIDARG;
    }
    x->depth = f && (f->ops & FORMATOP_ZSTENCIL);
    x->flags = f ? f->swz : 0;
    for (sf32 k = 0; k < x->parts; k++) {
        Res *r = &x->r[k];
        SfDesc *d = &r->d;
        const Sub *s = &x->sub[k];
        r->rt.handle = x->rt;
        d->dim = buffer ? 1 : a->Flags.Volume ? 4 : 3, d->format = f ? f->dx : 0;
        d->width = s->w, d->height = buffer ? 1 : s->h, d->depth = d->dim == 4 ? s->d : 1;
        d->mips = x->levels, d->array = chain || buffer ? 1 : a->SurfCount / x->levels;
        d->samples = a->MultisampleType == D3DDDIMULTISAMPLE_NONMASKABLE ? 2u << (a->MultisampleQuality > 2 ? 2 : a->MultisampleQuality) : a->MultisampleType ? a->MultisampleType : 1;
        if (d->samples > 1)
            d->samples = d->samples >= 4 ? 4 : 2;
        d->bind = buffer ? (a->Flags.IndexBuffer ? 2 : 1) : x->depth ? 0x48 : 8 | (f && f->ops & FORMATOP_OFFSCREEN_RENDERTARGET ? 0x20 : 0);
        d->misc = a->Flags.CubeMap ? 4 : 0;
        if (a->Flags.AutogenMipmap && !buffer) { // the runtime knows only the first
            sf32 m = d->width > d->height ? d->width : d->height;
            for (d->mips = 1; m >> d->mips; d->mips++)
                ;
        }
        r->size = total(d);
    }
    if (!x->sys) {
        if ((a->Flags.SharedResource || a->Flags.Primary || (a->Flags.RenderTarget && chain)) && x->r[0].d.samples == 1 && !x->depth && !allocate9(v, x, a)) {
            free9(x);
            return E_OUTOFMEMORY;
        }
        for (sf32 k = 0; k < x->parts; k++)
            announce(v, &x->r[k]);
    }
    a->hResource = x;
    return S_OK;
}
static HRESULT APIENTRY open_resource9(HANDLE h, D3DDDIARG_OPENRESOURCE *a) {
    Dev *v = &D9(h)->d;
    sf32 n = a->NumAllocations;
    say(v, "sfum9: open, %d allocations, private %d, size %d\n", n, a->PrivateDriverDataSize, n ? a->pOpenAllocationInfo[0].PrivateDriverDataSize : 0);
    R9 *x = n && n <= 16 ? new9(n, n) : 0;
    if (!x)
        return E_OUTOFMEMORY;
    for (sf32 k = 0; k < n; k++) {
        const SfAlloc *s = a->pOpenAllocationInfo[k].pPrivateDriverData;
        if (!s || a->pOpenAllocationInfo[k].PrivateDriverDataSize < sizeof *s || s->magic != SF_MAGIC) {
            free9(x);
            return E_INVALIDARG;
        }
        x->r[k].d = s->d, x->r[k].alloc = a->pOpenAllocationInfo[k].hAllocation, x->r[k].size = total(&s->d);
        x->sub[k] = (Sub){.w = s->d.width, .h = s->d.height, .d = 1, .newer = 1};
    }
    x->rt = a->hResource, x->opened = x->kernel = 1;
    x->fmt = x->r[0].d.format == 88 ? D3DDDIFMT_X8R8G8B8 : x->r[0].d.format == 28 ? D3DDDIFMT_A8B8G8R8 : D3DDDIFMT_A8R8G8B8;
    for (int i = 0; i < NFMT; i++)
        if (formats9[i].dx == x->r[0].d.format) {
            x->fmt = formats9[i].f9, x->flags = formats9[i].swz;
            break;
        }
    v->nalloc += n;
    for (sf32 k = 0; k < n; k++)
        announce(v, &x->r[k]);
    a->hResource = x;
    return S_OK;
}
static void drop_view(Dev *v, View *o) {
    if (o->id)
        unbind(v, o), drop_id(v, o->id);
    o->id = 0;
}
static HRESULT APIENTRY destroy_resource9(HANDLE h, HANDLE hr) {
    Dev9 *g = D9(h);
    Dev *v = &g->d;
    R9 *x = hr;
    if (!x)
        return S_OK;
    for (int i = 0; i < 20; i++)
        if (g->tex[i] == x)
            g->tex[i] = 0, g->dirty |= TEXTURES;
    for (int i = 0; i < 4; i++)
        if (g->rt[i] == x)
            g->rt[i] = 0, g->dirty |= TARGETS;
    if (g->z == x)
        g->z = 0, g->dirty |= TARGETS;
    for (int i = 0; i < 16; i++)
        if (g->vb[i] == x)
            g->vb[i] = 0;
    if (g->ib == x)
        g->ib = 0;
    if (!x->sys) {
        for (sf32 i = 0; i < x->nt; i++)
            drop_view(v, &x->t[i].v);
        drop_view(v, &x->srv[0]), drop_view(v, &x->srv[1]);
        int listed = 0;
        for (sf32 k = 0; k < x->parts; k++) {
            drop_id(v, x->r[k].id);
            listed |= x->r[k].alloc && x->r[k].batch == v->batch;
        }
        memset(g->lasttex, 0xff, sizeof g->lasttex), memset(g->lastt, 0xff, sizeof g->lastt), g->dirty |= TEXTURES | TARGETS; // numbers are used again
        if (x->kernel) {
            if (listed)
                flush(v);
            if (!x->opened) {
                D3DDDICB_DEALLOCATE a = {0};
                a.hResource = x->rt;
                v->cb.pfnDeallocateCb(v->rt.handle, &a);
            }
            v->nalloc -= x->parts;
        }
    }
    free9(x);
    return S_OK;
}
static View *target(Dev9 *g, R9 *x, sf32 sub, int srgb) {
    Dev *v = &g->d;
    const Fmt9 *f = format9(x->fmt);
    sf32 at;
    Res *r = part(x, sub, &at);
    srgb = srgb && f && f->srgb && !x->depth;
    for (sf32 i = 0; i < x->nt; i++)
        if (x->t[i].sub == sub && x->t[i].srgb == (sf32)srgb)
            return &x->t[i].v;
    if (x->nt == x->capt) { // their places may change: nothing may point to one then
        sf32 n = x->capt ? x->capt * 2 : 4;
        Target *t = get(n * sizeof *t);
        if (!t)
            return 0;
        memcpy(t, x->t, x->nt * sizeof *t);
        for (int i = 0; i < 8; i++)
            if (v->rtv[i] >= &x->t[0].v && x->nt && v->rtv[i] <= &x->t[x->nt - 1].v)
                v->rtv[i] = &t[(Target *)v->rtv[i] - x->t].v;
        if (x->nt && v->dsv >= &x->t[0].v && v->dsv <= &x->t[x->nt - 1].v)
            v->dsv = &t[(Target *)v->dsv - x->t].v;
        put(x->t);
        x->t = t, x->capt = n;
    }
    Target *t = &x->t[x->nt++];
    t->sub = sub, t->srgb = srgb;
    if (r->d.dim == 4)
        view(v, &t->v, r, SFV_RTV, r->d.format, 4, at, 1, 0, r->d.depth, 0);
    else
        view(v, &t->v, r, x->depth ? SFV_DSV : SFV_RTV, srgb ? f->srgb : r->d.format, 3, at % r->d.mips, 1, at / r->d.mips, 1, 0);
    return &t->v;
}
static View *texture9(Dev9 *g, R9 *x, int srgb) {
    const Fmt9 *f = format9(x->fmt);
    Res *r = &x->r[0];
    srgb = srgb && f && f->srgb;
    if (!x->srv[srgb].id)
        view(&g->d, &x->srv[srgb], r, SFV_SRV, x->depth ? (r->d.format == 45 ? 46 : 56) : srgb ? f->srgb : r->d.format, r->d.dim == 4 ? 4 : r->d.misc & 4 ? 5 : 3, 0, r->d.mips, 0, r->d.array, x->flags);
    return &x->srv[srgb];
}
static void copy9(Dev *v, Res *d, sf32 ds, sf32 x, sf32 y, sf32 z, Res *s, sf32 ss, const sf32 *b) { // b: x y z w h d
    room(v, 14, 2);
    use(v, d, 1), use(v, s, 0);
    sf32 *p = cmd(v, SFC_COPY, 14);
    p[0] = d->id, p[1] = ds, p[2] = x, p[3] = y, p[4] = z, p[5] = s->id, p[6] = ss;
    memcpy(p + 7, b, 24);
}
static HRESULT read_back(Dev9 *g, R9 *x, sf32 sub, void *to, sf32 pitch, sf32 slice, int wait) { // the GPU's contents of one subresource
    Dev *v = &g->d;
    sf32 at;
    Res *r = part(x, sub, &at), *t = get(sizeof *t), *flat = 0;
    if (!t)
        return E_OUTOFMEMORY;
    sf32 m = r->d.dim == 1 ? 0 : at % r->d.mips;
    t->d = r->d;
    t->d.width = r->d.dim == 1 ? r->d.width : sf_mip(r->d.width, m), t->d.height = r->d.dim == 1 ? 1 : sf_mip(r->d.height, m), t->d.depth = r->d.dim == 4 ? sf_mip(r->d.depth, m) : 1;
    t->d.mips = t->d.array = t->d.samples = 1, t->d.misc = 0;
    t->size = total(&t->d);
    if (r->d.samples > 1 && (flat = get(sizeof *flat))) { // averaged first
        flat->d = t->d, flat->size = t->size;
        announce(v, flat);
        room(v, 6, 2), use(v, r, 0);
        sf32 *p = cmd(v, SFC_RESOLVE, 6);
        p[0] = flat->id, p[1] = 0, p[2] = r->id, p[3] = at / r->d.mips, p[4] = r->d.format;
        r = flat, at = 0;
    }
    t->d.bind = 0;
    if (!allocate(v, t, 1, 0, 0)) {
        if (flat)
            drop_id(v, flat->id), put(flat);
        put(t);
        return E_OUTOFMEMORY;
    }
    announce(v, t);
    copy9(v, t, 0, 0, 0, 0, r, at, (sf32[6]){0});
    D3DDDICB_LOCKFLAGS f = {0};
    f.ReadOnly = f.LockEntire = 1;
    void *p;
    HRESULT e = lock(v, t, f, &p);
    if (e >= 0) {
        unsigned tp = (unsigned)t->size, ts = tp, b = 1, n = t->d.dim == 1 ? 1 : sf_bytes(t->d.format, &b);
        if (t->d.dim == 1)
            memcpy(to, p, (size_t)t->size);
        else {
            sf_layout(&t->d, 0, &tp, &ts);
            for (sf32 z = 0; z < t->d.depth; z++)
                for (sf32 y = 0; y < (t->d.height + b - 1) / b; y++)
                    memcpy((char *)to + (size_t)z * slice + (size_t)y * pitch, (char *)p + (size_t)z * ts + (size_t)y * tp, (t->d.width + b - 1) / b * n);
        }
        unlock(v, t);
    }
    if (flat)
        drop_id(v, flat->id), put(flat);
    drop_id(v, t->id);
    D3DDDICB_DEALLOCATE a = {0};
    a.NumAllocations = 1, a.HandleList = &t->alloc;
    flush(v);
    v->cb.pfnDeallocateCb(v->rt.handle, &a);
    v->nalloc--;
    put(t);
    return e;
}
static void place(const Res *r, sf32 at, sf32 x, sf32 y, sf32 z, sf64 *o, unsigned *p, unsigned *q) { // in our copy
    unsigned b = 1, n = r->d.dim == 1 ? 1 : sf_bytes(r->d.format, &b);
    *p = *q = (unsigned)r->size;
    *o = r->d.dim == 1 ? x : sf_layout(&r->d, at, p, q) + (sf64)z * *q + (sf64)(y / b) * *p + x / b * n;
}
static HRESULT APIENTRY lock9(HANDLE h, D3DDDIARG_LOCK *a) {
    Dev9 *g = D9(h);
    R9 *x = a->hResource;
    if (!x || a->SubResourceIndex >= x->n)
        return E_INVALIDARG;
    Sub *s = &x->sub[a->SubResourceIndex];
    sf32 X = 0, Y = 0, Z = 0, at;
    if (a->Flags.NotifyOnly)
        return S_OK;
    Res *r = part(x, a->SubResourceIndex, &at);
    if (a->Flags.RangeValid)
        X = a->Range.Offset;
    else if (a->Flags.AreaValid)
        X = a->Area.left, Y = a->Area.top;
    else if (a->Flags.BoxValid)
        X = a->Box.Left, Y = a->Box.Top, Z = a->Box.Front;
    if (x->sys) {
        unsigned b = 1, n = r->d.dim == 1 || !r->d.format ? 1 : sf_bytes(r->d.format, &b);
        a->pSurfData = (char *)s->mem + (size_t)Z * s->slice + (size_t)(Y / b) * s->pitch + X / b * n, a->Pitch = s->pitch, a->SlicePitch = s->slice;
        return S_OK;
    }
    if (!copies(x, r))
        return E_OUTOFMEMORY;
    sf64 o;
    unsigned p, q;
    if (s->newer && !a->Flags.Discard) {
        place(r, at, 0, 0, 0, &o, &p, &q);
        HRESULT e = read_back(g, x, a->SubResourceIndex, r->mem + o, p, q, 1);
        if (e < 0)
            return e;
        if (r->sent)
            memcpy(r->sent + o, r->mem + o, r->d.dim == 1 ? (size_t)r->size : (size_t)q * (r->d.dim == 4 ? sf_mip(r->d.depth, at % r->d.mips) : 1));
        s->newer = 0;
    }
    if (!s->locked++) {
        s->how = a->Flags, s->lo = 0, s->n = 0;
        if (a->Flags.RangeValid && X < r->size)
            s->lo = X, s->n = a->Range.Size && a->Range.Size < r->size - X ? a->Range.Size : (sf32)r->size - X;
    } else if (!a->Flags.ReadOnly)
        s->how.ReadOnly = 0, s->n = 0;
    place(r, at, X, Y, Z, &o, &p, &q);
    a->pSurfData = r->mem + o, a->Pitch = p, a->SlicePitch = q;
    return S_OK;
}
static HRESULT APIENTRY unlock9(HANDLE h, const D3DDDIARG_UNLOCK *a) {
    Dev *v = &D9(h)->d;
    R9 *x = a->hResource;
    if (!x || a->SubResourceIndex >= x->n)
        return E_INVALIDARG;
    Sub *s = &x->sub[a->SubResourceIndex];
    if (a->Flags.NotifyOnly || x->sys || !s->locked || --s->locked || s->how.ReadOnly)
        return S_OK;
    sf32 at, f = s->how.Discard ? SFU_DISCARD : s->how.NoOverwrite ? SFU_NOOVERWRITE : 0;
    Res *r = part(x, a->SubResourceIndex, &at);
    if (r->d.dim == 1 && s->n && s->n <= CHUNK) {
        sf32 lo = s->lo & ~3u, n = (s->lo + s->n + 3 & ~3u) - lo;
        if (lo + n > r->size)
            n = (sf32)r->size - lo;
        send_buffer(v, r, lo, n, r->mem + lo, f);
        if (r->sent)
            memcpy(r->sent + lo, r->mem + lo, n);
    } else
        send_changes(v, r, at, f);
    return S_OK;
}
static void upload9(Dev9 *g, R9 *x, sf32 sub, const sf32 *b, const void *data, sf32 pitch, sf32 slice) { // b: x y z w h d, of whole blocks
    Dev *v = &g->d;
    sf32 at;
    Res *r = part(x, sub, &at);
    if (r->d.samples > 1)
        return;
    send_texture(v, r, at, b[0], b[1], b[2], b[3], b[4], b[5], data, pitch, slice);
    if (r->mem && !x->sub[sub].newer) { // our copy stays right
        unsigned p, q, k, n = sf_bytes(r->d.format, &k);
        for (sf32 z = 0; z < b[5]; z++)
            for (sf32 y = 0; y < (b[4] + k - 1) / k; y++) {
                sf64 o;
                place(r, at, b[0], b[1] + y * k, b[2] + z, &o, &p, &q);
                memcpy(r->mem + o, (const char *)data + (size_t)z * slice + (size_t)y * pitch, (b[3] + k - 1) / k * n);
                memcpy(r->sent + o, r->mem + o, (b[3] + k - 1) / k * n);
            }
    } else
        x->sub[sub].newer = 1;
}
static int clip9(const R9 *x, sf32 sub, sf32 *b) { // 0: nothing is left
    const Sub *s = &x->sub[sub];
    if ((int)b[3] <= 0 || (int)b[4] <= 0 || (int)b[5] <= 0 || b[0] >= s->w || b[1] >= s->h || b[2] >= s->d)
        return 0;
    if (b[3] > s->w - b[0])
        b[3] = s->w - b[0];
    if (b[4] > s->h - b[1])
        b[4] = s->h - b[1];
    if (b[5] > s->d - b[2])
        b[5] = s->d - b[2];
    return 1;
}
static void from_system(Dev9 *g, R9 *d, sf32 ds, sf32 dx, sf32 dy, sf32 dz, const R9 *s, sf32 ss, const sf32 *from) {
    const Fmt9 *f = format9(d->fmt);
    sf32 b[6], k;
    memcpy(b, from, sizeof b);
    if (!f || !clip9(s, ss, b))
        return;
    const Sub *m = &s->sub[ss];
    unsigned n = sf_bytes(f->dx, &k);
    if (k > 1) { // whole blocks
        sf32 x1 = b[0] + b[3] + k - 1 & ~(k - 1), y1 = b[1] + b[4] + k - 1 & ~(k - 1);
        b[0] &= ~(k - 1), b[1] &= ~(k - 1), dx &= ~(k - 1), dy &= ~(k - 1);
        b[3] = x1 - b[0], b[4] = y1 - b[1];
    }
    sf32 to[6] = {dx, dy, dz, b[3], b[4], b[5]};
    if (!m->mem || !clip9(d, ds, to))
        return;
    upload9(g, d, ds, to, (const char *)m->mem + (size_t)b[2] * m->slice + (size_t)(b[1] / k) * m->pitch + b[0] / k * n, m->pitch, m->slice);
}
static HRESULT APIENTRY tex_blt9(HANDLE h, const D3DDDIARG_TEXBLT *a) {
    R9 *d = a->hDstResource, *s = a->hSrcResource;
    if (!d || !s)
        return E_INVALIDARG;
    sf32 skip = 0, faces = d->n / d->levels, sf = s->n / s->levels;
    while (skip + 1 < s->levels && s->sub[skip].w > d->sub[0].w)
        skip++;
    for (sf32 f = 0; f < faces && f < sf; f++) {
        if (d->f.CubeMap && a->CubeMapFace < 6 && f != a->CubeMapFace)
            continue;
        for (sf32 m = 0; m < d->levels && m + skip < s->levels; m++) {
            sf32 x = a->SrcRect.left >> m, y = a->SrcRect.top >> m;
            sf32 b[6] = {x, y, 0, (a->SrcRect.right + (1 << m) - 1 >> m) - x, (a->SrcRect.bottom + (1 << m) - 1 >> m) - y, 1};
            if (!b[3]) b[3] = 1;
            if (!b[4]) b[4] = 1;
            sf32 ds = f * d->levels + m, ss = f * s->levels + m + skip;
            if (s->sys)
                from_system(D9(h), d, ds, a->DstPoint.x >> m, a->DstPoint.y >> m, 0, s, ss, b);
            else if (clip9(s, ss, b)) {
                sf32 da, sa;
                Res *q = part(d, ds, &da), *p = part(s, ss, &sa);
                copy9(&D9(h)->d, q, da, a->DstPoint.x >> m, a->DstPoint.y >> m, 0, p, sa, b);
                d->sub[ds].newer = 1;
            }
        }
    }
    return S_OK;
}
static HRESULT APIENTRY vol_blt9(HANDLE h, const D3DDDIARG_VOLUMEBLT *a) {
    R9 *d = a->hDstResource, *s = a->hSrcResource;
    if (!d || !s)
        return E_INVALIDARG;
    for (sf32 m = 0; m < d->levels && m < s->levels; m++) {
        sf32 r = (1 << m) - 1, b[6] = {a->SrcBox.Left >> m, a->SrcBox.Top >> m, a->SrcBox.Front >> m};
        b[3] = (a->SrcBox.Right + r >> m) - b[0], b[4] = (a->SrcBox.Bottom + r >> m) - b[1], b[5] = (a->SrcBox.Back + r >> m) - b[2];
        for (int k = 3; k < 6; k++)
            b[k] += !b[k];
        if (s->sys)
            from_system(D9(h), d, m, a->DstX >> m, a->DstY >> m, a->DstZ >> m, s, m, b);
        else if (clip9(s, m, b))
            copy9(&D9(h)->d, &d->r[0], m, a->DstX >> m, a->DstY >> m, a->DstZ >> m, &s->r[0], m, b), d->sub[m].newer = 1;
    }
    return S_OK;
}
static HRESULT APIENTRY buf_blt9(HANDLE h, const D3DDDIARG_BUFFERBLT *a) {
    Dev *v = &D9(h)->d;
    R9 *d = a->hDstResource, *s = a->hSrcResource;
    if (!d || !s)
        return E_INVALIDARG;
    Res *r = &d->r[0];
    const unsigned char *from = s->sys ? s->sub[0].mem : s->r[0].mem;
    sf32 o = a->SrcRange.Offset, n = a->SrcRange.Size, to = a->Offset;
    if (!from || o >= s->sub[0].w || to >= r->size || !copies(d, r))
        return S_OK;
    if (n > s->sub[0].w - o)
        n = s->sub[0].w - o;
    if (n > r->size - to)
        n = (sf32)r->size - to;
    memcpy(r->mem + to, from + o, n);
    if (r->sent)
        memcpy(r->sent + to, from + o, n);
    sf32 lo = to & ~3u, hi = to + n + 3 & ~3u;
    if (hi > r->size)
        hi = (sf32)r->size;
    send_buffer(v, r, lo, hi - lo, r->mem + lo, 0);
    return S_OK;
}
static HRESULT APIENTRY blt9(HANDLE h, const D3DDDIARG_BLT *a) {
    Dev9 *g = D9(h);
    Dev *v = &g->d;
    R9 *d = a->hDstResource, *s = a->hSrcResource;
    sf32 ds = a->DstSubResourceIndex, ss = a->SrcSubResourceIndex, da, sa;
    if (!d || !s || ds >= d->n || ss >= s->n)
        return E_INVALIDARG;
    int sw = a->SrcRect.right - a->SrcRect.left, sh = a->SrcRect.bottom - a->SrcRect.top, dw = a->DstRect.right - a->DstRect.left, dh = a->DstRect.bottom - a->DstRect.top;
    int same = sw == dw && sh == dh && !a->Flags.MirrorLeftRight && !a->Flags.MirrorUpDown;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return S_OK;
    sf32 b[6] = {a->SrcRect.left, a->SrcRect.top, 0, sw, sh, 1};
    if (d->sys) { // the runtime reads a target
        const Fmt9 *f = format9(s->fmt);
        Sub *t = &d->sub[ds];
        if (!f || !t->mem || !same)
            return E_INVALIDARG;
        if (s->sys) {
            unsigned k, n = sf_bytes(f->dx, &k);
            if (clip9(s, ss, b))
                for (sf32 y = 0; y < (b[4] + k - 1) / k; y++)
                    memcpy((char *)t->mem + (size_t)(a->DstRect.top / k + y) * t->pitch + a->DstRect.left / k * n, (const char *)s->sub[ss].mem + (size_t)(b[1] / k + y) * s->sub[ss].pitch + b[0] / k * n, (b[3] + k - 1) / k * n);
            return S_OK;
        }
        const Sub *m = &s->sub[ss];
        if (!b[0] && !b[1] && b[3] == m->w && b[4] == m->h && !a->DstRect.left && !a->DstRect.top && t->w >= m->w && t->h >= m->h)
            return read_back(g, s, ss, (void *)t->mem, t->pitch, t->slice, 1);
        unsigned k, n = sf_bytes(f->dx, &k), p = ((m->w + k - 1) / k * n + 15) & ~15u;
        char *x = get((size_t)p * ((m->h + k - 1) / k));
        HRESULT e = x ? read_back(g, s, ss, x, p, p, 1) : E_OUTOFMEMORY;
        if (e >= 0 && clip9(s, ss, b))
            for (sf32 y = 0; y < (b[4] + k - 1) / k; y++)
                memcpy((char *)t->mem + (size_t)(a->DstRect.top / k + y) * t->pitch + a->DstRect.left / k * n, x + (size_t)(b[1] / k + y) * p + b[0] / k * n, (b[3] + k - 1) / k * n);
        put(x);
        return e;
    }
    if (s->sys) {
        if (!same || d->fmt != s->fmt)
            say(v, "sfum9: a blit from memory that changes size or format\n");
        from_system(g, d, ds, a->DstRect.left, a->DstRect.top, 0, s, ss, b);
        return S_OK;
    }
    Res *q = part(d, ds, &da), *p = part(s, ss, &sa);
    d->sub[ds].newer = 1;
    sf32 all = !b[0] && !b[1] && b[3] == s->sub[ss].w && b[4] == s->sub[ss].h && !a->DstRect.left && !a->DstRect.top && d->sub[ds].w == b[3] && d->sub[ds].h == b[4];
    if (p->d.samples > 1 && q->d.samples == 1 && same && all && !s->depth && p->d.format == q->d.format) {
        room(v, 6, 2), use(v, q, 1), use(v, p, 0);
        sf32 *w = cmd(v, SFC_RESOLVE, 6);
        w[0] = q->id, w[1] = da, w[2] = p->id, w[3] = sa / p->d.mips, w[4] = q->d.format;
        return S_OK;
    }
    if (same && p->d.samples == q->d.samples && (p->d.format == q->d.format || (p->d.format == 88 && q->d.format == 87) || (p->d.format == 87 && q->d.format == 88))) {
        if (clip9(s, ss, b))
            copy9(v, q, da, a->DstRect.left, a->DstRect.top, 0, p, sa, b);
        return S_OK;
    }
    if (d->depth || s->depth || !(q->d.bind & 0x20)) {
        say(v, "sfum9: a blit from format %d to %d\n", s->fmt, d->fmt);
        return S_OK;
    }
    View *t = target(g, d, ds, a->Flags.LinearToSrgb), from = {0};
    if (!t)
        return E_OUTOFMEMORY;
    view(v, &from, p, SFV_SRV, p->d.format, p->d.dim == 4 ? 4 : 3, sa % p->d.mips, 1, sa / p->d.mips, 1, s->flags);
    room(v, 12, 2), use(v, q, 1), use(v, p, 0);
    sf32 *w = cmd(v, SFC_BLT9, 12);
    w[0] = t->id, w[1] = from.id;
    const RECT *r = &a->SrcRect;
    w[2] = r->left, w[3] = r->top, w[4] = r->right, w[5] = r->bottom;
    if (a->Flags.MirrorLeftRight)
        w[2] = r->right, w[4] = r->left;
    if (a->Flags.MirrorUpDown)
        w[3] = r->bottom, w[5] = r->top;
    memcpy(w + 6, &a->DstRect, 16);
    w[10] = a->Flags.Linear;
    drop_id(v, from.id);
    return S_OK;
}
static void fill9(Dev *v, View *t, sf32 kind, const sf32 *c, sf32 n, const RECT *r) {
    for (sf32 i = 0; i < n; i += 64) {
        sf32 k = n - i > 64 ? 64 : n - i;
        room(v, 8 + k * 4, 1);
        use(v, t->r, 1);
        sf32 *p = cmd(v, SFC_FILL9, 8 + k * 4);
        p[0] = t->id, p[1] = kind, p[2] = c[0], p[3] = c[1], p[4] = c[2], p[5] = c[3], p[6] = k;
        memcpy(p + 7, r + i, k * 16);
    }
}
static HRESULT APIENTRY color_fill9(HANDLE h, const D3DDDIARG_COLORFILL *a) {
    Dev9 *g = D9(h);
    R9 *x = a->hResource;
    float c[4];
    if (!x || a->SubResourceIndex >= x->n || x->sys)
        return S_OK;
    sf32 at;
    if (!(part(x, a->SubResourceIndex, &at)->d.bind & 0x20)) {
        say(&g->d, "sfum9: a fill of format %d\n", x->fmt);
        return S_OK;
    }
    View *t = target(g, x, a->SubResourceIndex, 0);
    rgba(a->Color, c);
    if (t)
        fill9(&g->d, t, 0, (sf32 *)c, 1, &a->DstRect), x->sub[a->SubResourceIndex].newer = 1;
    return S_OK;
}
static HRESULT APIENTRY depth_fill9(HANDLE h, const D3DDDIARG_DEPTHFILL *a) {
    Dev9 *g = D9(h);
    R9 *x = a->hResource;
    if (!x || a->SubResourceIndex >= x->n || !x->depth)
        return S_OK;
    View *t = target(g, x, a->SubResourceIndex, 0);
    int d16 = x->r[0].d.format == 55;
    sf32 c[4] = {f2u(d16 ? (a->Depth & 0xffff) / 65535.f : (a->Depth >> 8) / 16777215.f), a->Depth & 255};
    if (t)
        fill9(&g->d, t, d16 ? 1 : 3, c, 1, &a->DstRect);
    return S_OK;
}
static HRESULT APIENTRY mips9(HANDLE h, const D3DDDIARG_GENERATEMIPSUBLEVELS *a) {
    R9 *x = a->hResource;
    if (x && !x->sys && x->r[0].d.mips > 1 && !x->depth)
        *simple(&D9(h)->d, SFC_MIPS, 2) = texture9(D9(h), x, 0)->id;
    return S_OK;
}

/* ---- state ---- */
static HRESULT APIENTRY render_state9(HANDLE h, const D3DDDIARG_RENDERSTATE *a) {
    if ((sf32)a->State < 256 && D9(h)->rs[a->State] != a->Value)
        D9(h)->rs[a->State] = a->Value, D9(h)->dirty |= STATES | (a->State == D3DRS_SRGBWRITEENABLE ? TARGETS : 0) | (a->State == D3DRS_SCISSORTESTENABLE ? VIEWPORT : 0);
    return S_OK;
}
static HRESULT APIENTRY w_info9(HANDLE h, const D3DDDIARG_WINFO *a) { D9(h)->wfog = a->WNear != 1 || a->WFar != 1, D9(h)->dirty |= STATES; return S_OK; }
static HRESULT APIENTRY validate9(HANDLE h, D3DDDIARG_VALIDATETEXTURESTAGESTATE *a) { a->NumPasses = 1; return S_OK; }
static int stage9(sf32 s) { return s < 16 ? (int)s : s >= 257 && s <= 260 ? (int)s - 257 + 16 : s < 20 ? (int)s : -1; } // 256 is the displacement map
static HRESULT APIENTRY stage_state9(HANDLE h, const D3DDDIARG_TEXTURESTAGESTATE *a) {
    int s = stage9(a->Stage);
    sf32 t = a->State;
    if (s < 0 || t >= 40)
        return S_OK;
    sf32 *p = D9(h)->ss[s];
    if (t == 12) // both
        p[13] = p[14] = a->Value;
    else if (p[t] == a->Value)
        return S_OK;
    p[t] = a->Value;
    D9(h)->dirty |= STATES | TEXTURES;
    return S_OK;
}
static HRESULT APIENTRY set_texture9(HANDLE h, UINT stage, HANDLE t) {
    int s = stage9(stage);
    R9 *x = t;
    if (s >= 0 && D9(h)->tex[s] != x)
        D9(h)->tex[s] = x, D9(h)->dirty |= TEXTURES | STATES;
    return S_OK;
}
static HRESULT APIENTRY set_ps9(HANDLE h, HANDLE s) { D9(h)->ps = s, D9(h)->dirty |= STATES; return S_OK; }
static HRESULT APIENTRY set_vs9(HANDLE h, HANDLE s) { D9(h)->vs = s, D9(h)->dirty |= STATES; return S_OK; }
static HRESULT APIENTRY set_decl9(HANDLE h, HANDLE s) { D9(h)->decl = s, D9(h)->dirty |= STATES | INPUTS; return S_OK; }
static void set9(Dev9 *g, sf32 at, sf32 words) { // sends what is wanted there if the Mac has something else
    const sf32 *w = (sf32 *)&g->want + at;
    sf32 *o = (sf32 *)&g->have + at;
    for (sf32 i = 0; i < words;) {
        while (i < words && g->sent && w[i] == o[i])
            i++;
        sf32 j = i, last = i;
        while (j < words && j < last + 8 && j - i < 4096) // a short stretch that is equal goes along
            if (!g->sent || w[j] != o[j])
                last = ++j;
            else
                j++;
        if (last == i)
            break;
        sf32 *p = simple(&g->d, SFC_SET9, 2 + last - i);
        *p++ = at + i;
        memcpy(p, w + i, (last - i) * 4);
        memcpy(o + i, w + i, (last - i) * 4);
        i = last;
    }
}
#define AT9(FIELD) ((sf32)(offsetof(Sf9Shadow, FIELD) / 4))
static void const9(HANDLE h, int s, int kind, UINT first, UINT n, const void *data) {
    Dev9 *g = D9(h);
    UINT most = kind ? 16 : 256, size = kind == 2 ? 1 : 4;
    if (first >= most)
        return;
    if (n > most - first)
        n = most - first;
    Sf9Const *c = &g->want.c[s];
    sf32 *to = kind == 0 ? (sf32 *)c->c[first] : kind == 1 ? (sf32 *)c->i[first] : &c->b[first];
    memcpy(to, data, n * size * 4);
    if (g->sent)
        set9(g, (sf32)(to - (sf32 *)&g->want), n * size);
}
static HRESULT APIENTRY vs_f9(HANDLE h, const D3DDDIARG_SETVERTEXSHADERCONST *a, const void *p) { const9(h, 0, 0, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY vs_i9(HANDLE h, const D3DDDIARG_SETVERTEXSHADERCONSTI *a, const INT *p) { const9(h, 0, 1, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY vs_b9(HANDLE h, const D3DDDIARG_SETVERTEXSHADERCONSTB *a, const BOOL *p) { const9(h, 0, 2, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY ps_f9(HANDLE h, const D3DDDIARG_SETPIXELSHADERCONST *a, const FLOAT *p) { const9(h, 1, 0, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY ps_i9(HANDLE h, const D3DDDIARG_SETPIXELSHADERCONSTI *a, const INT *p) { const9(h, 1, 1, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY ps_b9(HANDLE h, const D3DDDIARG_SETPIXELSHADERCONSTB *a, const BOOL *p) { const9(h, 1, 2, a->Register, a->Count, p); return S_OK; }
static HRESULT APIENTRY stream_um9(HANDLE h, const D3DDDIARG_SETSTREAMSOURCEUM *a, const void *p) {
    if (a->Stream < 16)
        D9(h)->um[a->Stream] = p, D9(h)->stride[a->Stream] = a->Stride, D9(h)->vb[a->Stream] = 0, D9(h)->vboff[a->Stream] = 0;
    return S_OK;
}
static HRESULT APIENTRY stream9(HANDLE h, const D3DDDIARG_SETSTREAMSOURCE *a) {
    if (a->Stream < 16)
        D9(h)->um[a->Stream] = 0, D9(h)->stride[a->Stream] = a->Stride, D9(h)->vb[a->Stream] = a->hVertexBuffer, D9(h)->vboff[a->Stream] = a->Offset;
    return S_OK;
}
static HRESULT APIENTRY freq9(HANDLE h, const D3DDDIARG_SETSTREAMSOURCEFREQ *a) {
    if (a->Stream < 16 && D9(h)->freq[a->Stream] != a->Divider)
        D9(h)->freq[a->Stream] = a->Divider, D9(h)->dirty |= INPUTS;
    return S_OK;
}
static HRESULT APIENTRY indices9(HANDLE h, const D3DDDIARG_SETINDICES *a) { D9(h)->ib = a->hIndexBuffer, D9(h)->ibsize = a->Stride, D9(h)->uib = 0; return S_OK; }
static HRESULT APIENTRY indices_um9(HANDLE h, UINT size, const void *p) { D9(h)->uib = p, D9(h)->uibsize = size, D9(h)->ib = 0; return S_OK; }
static HRESULT APIENTRY viewport9(HANDLE h, const D3DDDIARG_VIEWPORTINFO *a) { D9(h)->vp = *a, D9(h)->dirty |= VIEWPORT | STATES; return S_OK; }
static HRESULT APIENTRY zrange9(HANDLE h, const D3DDDIARG_ZRANGE *a) { D9(h)->zr = *a, D9(h)->dirty |= VIEWPORT; return S_OK; }
static HRESULT APIENTRY scissor9(HANDLE h, const RECT *r) { D9(h)->sc = *r, D9(h)->dirty |= VIEWPORT; return S_OK; }
static HRESULT APIENTRY plane9(HANDLE h, const D3DDDIARG_SETCLIPPLANE *a) {
    if (a->Index < 6)
        memcpy(D9(h)->want.st.clip[a->Index], a->Plane, 16), D9(h)->dirty |= STATES;
    return S_OK;
}
static HRESULT APIENTRY target9(HANDLE h, const D3DDDIARG_SETRENDERTARGET *a) {
    if (a->RenderTargetIndex < 4)
        D9(h)->rt[a->RenderTargetIndex] = a->hRenderTarget, D9(h)->rtsub[a->RenderTargetIndex] = a->SubResourceIndex, D9(h)->dirty |= TARGETS | STATES;
    return S_OK;
}
static HRESULT APIENTRY depth9(HANDLE h, const D3DDDIARG_SETDEPTHSTENCIL *a) { D9(h)->z = a->hZBuffer, D9(h)->dirty |= TARGETS | STATES; return S_OK; }
static float *matrix9(Dev9 *g, sf32 t) {
    return t == 2 ? g->want.st.view[0] : t == 3 ? g->want.st.proj[0] : t >= 16 && t < 24 ? g->want.st.texture[t - 16][0] : t >= 256 && t < 512 ? g->world[t - 256] : t == 1 ? g->world[0] : t >= 4 && t < 7 ? g->world[t - 3] : 0;
}
static HRESULT APIENTRY transform9(HANDLE h, const D3DDDIARG_SETTRANSFORM *a) {
    float *m = matrix9(D9(h), a->TransformType);
    if (m)
        memcpy(m, &a->Matrix, 64), D9(h)->dirty |= STATES;
    return S_OK;
}
static HRESULT APIENTRY multiply9(HANDLE h, const D3DDDIARG_MULTIPLYTRANSFORM *a) {
    float *m = matrix9(D9(h), a->TransformType), r[16];
    const float *b = (const float *)&a->Matrix;
    if (!m)
        return S_OK;
    for (int i = 0; i < 16; i++) {
        r[i] = 0;
        for (int k = 0; k < 4; k++)
            r[i] += b[i / 4 * 4 + k] * m[k * 4 + i % 4];
    }
    memcpy(m, r, 64), D9(h)->dirty |= STATES;
    return S_OK;
}
static HRESULT APIENTRY material9(HANDLE h, const D3DDDIARG_SETMATERIAL *a) { memcpy(D9(h)->want.st.material, a, 68), D9(h)->dirty |= STATES; return S_OK; }
static HRESULT APIENTRY light9(HANDLE h, const D3DDDIARG_SETLIGHT *a, const D3DDDI_LIGHT *l) {
    if (a->Index >= 64)
        return S_OK;
    if (a->DataType == D3DDDI_SETLIGHT_DATA && l)
        D9(h)->light[a->Index] = *l;
    else
        D9(h)->lit[a->Index] = a->DataType == D3DDDI_SETLIGHT_ENABLE;
    D9(h)->dirty |= STATES;
    return S_OK;
}

/* ---- shaders and layouts ---- */
static HRESULT shader9(Dev *v, int pixel, const UINT *code, UINT bytes, HANDLE *o) {
    Sh9 *s = get(sizeof *s);
    if (!s || bytes < 8 || bytes > 1 << 20) {
        put(s);
        return s ? E_INVALIDARG : E_OUTOFMEMORY;
    }
    s->id = new_id(v), s->major = code[0] >> 8 & 255;
    bytes &= ~3u;
    for (sf32 at = 0; at < bytes;) {
        sf32 k = bytes - at > CHUNK ? CHUNK : bytes - at, *p = simple(v, SFC_BLOB, 3 + k / 4);
        p[0] = at, p[1] = bytes;
        memcpy(p + 2, (const char *)code + at, k);
        at += k;
    }
    sf32 *p = simple(v, SFC_SHADER9, 4);
    p[0] = s->id, p[1] = pixel, p[2] = bytes / 4;
    *o = s;
    return S_OK;
}
static HRESULT APIENTRY create_vs9(HANDLE h, D3DDDIARG_CREATEVERTEXSHADERFUNC *a, const UINT *c) { return shader9(&D9(h)->d, 0, c, a->Size, &a->ShaderHandle); }
static HRESULT APIENTRY create_ps9(HANDLE h, D3DDDIARG_CREATEPIXELSHADER *a, const UINT *c) { return shader9(&D9(h)->d, 1, c, a->CodeSize, &a->ShaderHandle); }
static HRESULT APIENTRY delete_shader9(HANDLE h, HANDLE o) {
    Dev9 *g = D9(h);
    Sh9 *s = o;
    if (!s)
        return S_OK;
    if (g->vs == s)
        g->vs = 0;
    if (g->ps == s)
        g->ps = 0;
    g->dirty |= STATES;
    drop_id(&g->d, s->id);
    put(s);
    return S_OK;
}
static HRESULT APIENTRY create_decl9(HANDLE h, D3DDDIARG_CREATEVERTEXSHADERDECL *a, const D3DDDIVERTEXELEMENT *e) {
    Decl9 *d = get(sizeof *d);
    if (!d)
        return E_OUTOFMEMORY;
    for (UINT i = 0; i < a->NumVertexElements && d->n < 16; i++)
        if (e[i].Type < 17 && e[i].Stream < 16) {
            d->pre |= e[i].Usage == D3DDECLUSAGE_POSITIONT && !e[i].UsageIndex;
            d->psize |= e[i].Usage == D3DDECLUSAGE_PSIZE;
            d->e[d->n++] = e[i];
        }
    a->ShaderHandle = d;
    return S_OK;
}
static HRESULT APIENTRY delete_decl9(HANDLE h, HANDLE o) {
    if (D9(h)->decl == o)
        D9(h)->decl = 0, D9(h)->dirty |= STATES | INPUTS;
    put(o);
    return S_OK;
}
static sf32 object9(Dev9 *g, sf32 op, const sf32 *w, sf32 n) { // the one with these contents
    sf32 k = op * 0x9e3779b9u;
    for (sf32 i = 0; i < n; i++)
        k = (k ^ w[i]) * 0x01000193u, k ^= k >> 15;
    k |= 1;
    if (g->nobj > OBJS * 3 / 4) {
        for (int i = 0; i < OBJS; i++)
            if (g->obj[i].id)
                drop_id(&g->d, g->obj[i].id), g->obj[i].id = 0;
        g->nobj = 0;
        memset(g->lastobj, 0xff, sizeof g->lastobj), memset(g->lastsamp, 0xff, sizeof g->lastsamp);
        g->dirty |= EVERYTHING;
    }
    for (sf32 i = k % OBJS;; i = (i + 1) % OBJS) {
        Obj9 *o = &g->obj[i];
        if (!o->id) {
            o->id = new_id(&g->d), o->hash = k, o->n = n, g->nobj++;
            memcpy(o->w, w, n * 4);
            sf32 *p = simple(&g->d, op, 2 + n);
            *p++ = o->id;
            memcpy(p, w, n * 4);
            return o->id;
        }
        if (o->hash == k && o->n == n) {
            sf32 j = 0;
            while (j < n && o->w[j] == w[j])
                j++;
            if (j == n)
                return o->id;
        }
    }
}

/* ---- work ---- */
static void targets9(Dev9 *g) {
    Dev *v = &g->d;
    sf32 w[5] = {0}, srgb = g->rs[D3DRS_SRGBWRITEENABLE];
    for (int i = 0; i < 4; i++) {
        R9 *x = g->rt[i];
        View *t = x && !x->sys && g->rtsub[i] < x->n && x->fmt != MAKEFOURCC('N', 'U', 'L', 'L') && x->fmt ? target(g, x, g->rtsub[i], srgb) : 0;
        v->rtv[i] = t, w[1 + i] = t ? t->id : 0;
        if (t)
            x->sub[g->rtsub[i]].newer = 1;
    }
    View *z = g->z && g->z->depth ? target(g, g->z, 0, 0) : 0;
    for (int i = 0; i < 4; i++) // target() may have moved one
        if (v->rtv[i])
            v->rtv[i] = target(g, g->rt[i], g->rtsub[i], srgb);
    v->dsv = z, w[0] = z ? z->id : 0, v->fresh = 1;
    if (!differ(w, g->lastt, 16) && w[4] == g->lastt[4])
        return;
    memcpy(g->lastt, w, sizeof w);
    sf32 *p = simple(v, SFC_SET_TARGETS, 7);
    p[0] = w[0], p[1] = 4;
    memcpy(p + 2, w + 1, 16);
}
static void textures9(Dev9 *g) {
    Dev *v = &g->d;
    for (int i = 0; i < 20; i++) {
        int stage = i >= 16, slot = i & 15;
        sf32 *s = g->ss[i];
        R9 *x = g->tex[i];
        int kind = !x || x->sys || x->r[0].d.samples > 1 ? 0 : x->r[0].d.dim == 4 ? 2 : x->r[0].d.misc & 4 ? 3 : x->r[0].d.dim == 3 ? 1 : 0, cmp = kind && x->depth && !x->flags;
        g->want.key[0].sampler[i] = g->want.key[1].sampler[i] = (uint8_t)(kind | cmp * 8);
        View *t = kind ? texture9(g, x, s[D3DDDITSS_SRGBTEXTURE] != 0) : 0;
        v->srv[stage][slot] = t;
        sf32 id = t ? t->id : 0;
        if (g->lasttex[stage][slot] != id) {
            sf32 *p = simple(v, SFC_SET_SRV, 4);
            p[0] = stage, p[1] = slot, p[2] = g->lasttex[stage][slot] = id;
        }
        if (!t)
            continue;
        sf32 w[12] = {0}, min = s[D3DDDITSS_MINFILTER], mag = s[D3DDDITSS_MAGFILTER], mip = s[D3DDDITSS_MIPFILTER];
        float c[4];
        w[0] = (min >= 2 ? 0x10 : 0) | (mag >= 2 ? 4 : 0) | (mip >= 2 ? 1 : 0);
        if (min == 3 && mip)
            w[0] = 0x55;
        if (cmp)
            w[0] |= 0x80, w[6] = 4;
        w[1] = s[D3DDDITSS_ADDRESSU], w[2] = s[D3DDDITSS_ADDRESSV], w[3] = s[D3DDDITSS_ADDRESSW];
        for (int k = 1; k < 4; k++)
            if (w[k] < 1 || w[k] > 5)
                w[k] = 1;
        w[4] = s[D3DDDITSS_MIPMAPLODBIAS], w[5] = s[D3DDDITSS_MAXANISOTROPY] ? s[D3DDDITSS_MAXANISOTROPY] : 1;
        rgba(s[D3DDDITSS_BORDERCOLOR], c);
        if (w[1] == 4 || w[2] == 4 || w[3] == 4)
            memcpy(w + 7, c, 16);
        w[11] = 0;
        sf32 sw[13];
        memcpy(sw, w, 44);
        sw[11 - 0] = f2u((float)s[D3DDDITSS_MAXMIPLEVEL]), sw[12] = f2u(mip ? 1000.f : (float)s[D3DDDITSS_MAXMIPLEVEL]);
        id = object9(g, SFC_SAMPLER, sw, 13);
        if (g->lastsamp[stage][slot] != id) {
            sf32 *p = simple(v, SFC_SET_SAMPLER, 4);
            p[0] = stage, p[1] = slot, p[2] = g->lastsamp[stage][slot] = id;
        }
    }
    v->top[0] = 16, v->top[1] = 4, v->fresh = 1;
}
static void set_object9(Dev9 *g, int k, sf32 op, sf32 id, const sf32 *more, sf32 n) {
    sf32 *p = simple(&g->d, op, 2 + n);
    *p++ = id;
    memcpy(p, more, n * 4);
    g->lastobj[k] = id;
}
static void states9(Dev9 *g) {
    const sf32 *s = g->rs;
    sf32 w[66] = {0}, id;
    /* blending */
    int x8 = g->rt[0] && (g->rt[0]->flags >> 17 & 7) == 6; // no alpha there: it reads as 1
    sf32 src = s[D3DRS_SRCBLEND], dst = s[D3DRS_DESTBLEND], op = s[D3DRS_BLENDOP], sa, da, oa;
    if (src == 12 || src == 13)
        dst = src == 12 ? 6 : 5, src = src == 12 ? 5 : 6;
    sa = src, da = dst, oa = op;
    if (s[D3DRS_SEPARATEALPHABLENDENABLE])
        sa = s[D3DRS_SRCBLENDALPHA], da = s[D3DRS_DESTBLENDALPHA], oa = s[D3DRS_BLENDOPALPHA];
    if (x8)
        src = src == 7 ? 2 : src == 8 ? 1 : src, dst = dst == 7 ? 2 : dst == 8 ? 1 : dst;
    static const unsigned char alpha[18] = {0, 1, 2, 5, 6, 5, 6, 7, 8, 7, 8, 2, 5, 6, 14, 15, 5, 6};
    w[0] = s[D3DRS_ADAPTIVETESS_Y] == MAKEFOURCC('A', 'T', 'O', 'C'), w[1] = 1;
    for (int i = 0; i < 8; i++) {
        sf32 *t = w + 2 + i * 8;
        t[0] = i < 4 && s[D3DRS_ALPHABLENDENABLE], t[7] = i == 0 ? s[D3DRS_COLORWRITEENABLE] & 15 : i < 4 ? s[D3DRS_COLORWRITEENABLE1 + i - 1] & 15 : 15;
        t[1] = src, t[2] = dst, t[3] = op ? op : 1, t[4] = sa < 18 ? alpha[sa] : 2, t[5] = da < 18 ? alpha[da] : 1, t[6] = oa ? oa : 1;
    }
    id = object9(g, SFC_BLEND, w, 66);
    sf32 bf[5];
    rgba(s[D3DRS_BLENDFACTOR], (float *)bf);
    bf[4] = s[D3DRS_MULTISAMPLEMASK];
    if (id != g->lastobj[0] || differ(bf, g->lastobj + 4, 16))
        set_object9(g, 0, SFC_SET_BLEND, id, bf, 5), memcpy(g->lastobj + 4, bf, 16);
    /* depth and stencil */
    sf32 z[14] = {s[D3DRS_ZENABLE] != 0, s[D3DRS_ZENABLE] && s[D3DRS_ZWRITEENABLE], s[D3DRS_ZFUNC], s[D3DRS_STENCILENABLE] != 0, s[D3DRS_STENCILMASK] & 255, s[D3DRS_STENCILWRITEMASK] & 255,
        s[D3DRS_STENCILFAIL], s[D3DRS_STENCILZFAIL], s[D3DRS_STENCILPASS], s[D3DRS_STENCILFUNC]};
    if (s[D3DRS_TWOSIDEDSTENCILMODE]) // the second is for counterclockwise triangles, which are our backs
        z[10] = s[D3DRS_CCW_STENCILFAIL], z[11] = s[D3DRS_CCW_STENCILZFAIL], z[12] = s[D3DRS_CCW_STENCILPASS], z[13] = s[D3DRS_CCW_STENCILFUNC];
    else
        memcpy(z + 10, z + 6, 16);
    id = object9(g, SFC_DEPTH, z, 14);
    sf32 ref = s[D3DRS_STENCILREF] & 255;
    if (id != g->lastobj[1] || ref != g->lastobj[3])
        set_object9(g, 1, SFC_SET_DEPTH, id, &ref, 1), g->lastobj[3] = ref;
    /* triangles */
    sf32 r[9] = {s[D3DRS_FILLMODE] == 2 ? 2 : 3, s[D3DRS_CULLMODE], 0, 0 /* see view9 */, 0, s[D3DRS_SLOPESCALEDEPTHBIAS], s[D3DRS_CLIPPING] != 0, 1, s[D3DRS_MULTISAMPLEANTIALIAS] != 0};
    if (r[1] < 1 || r[1] > 3)
        r[1] = 1;
    id = object9(g, SFC_RASTER, r, 9);
    if (id != g->lastobj[2])
        set_object9(g, 2, SFC_SET_RASTER, id, 0, 0);
    /* what the shaders are made from */
    Sf9State *t = &g->want.st;
    Sf9Key *vk = &g->want.key[0], *pk = &g->want.key[1];
    const Decl9 *d = g->decl;
    float W = g->vp.Width ? (float)g->vp.Width : 1, H = g->vp.Height ? (float)g->vp.Height : 1;
    int pre = d && d->pre, fog = s[D3DRS_FOGENABLE] != 0 && !(g->ps && g->ps->major >= 3);
    const Sh9 *vs = pre ? 0 : g->vs; // whatever shader is set then does not count
    memset(vk->in, 0, sizeof vk->in);
    for (sf32 i = 0; d && i < d->n; i++) {
        int y = d->e[i].Type;
        vk->in[i] = (Sf9In){d->e[i].Usage, d->e[i].UsageIndex, y == D3DDECLTYPE_D3DCOLOR ? 1 : y == D3DDECLTYPE_UBYTE4 ? 2 : y == D3DDECLTYPE_SHORT2 || y == D3DDECLTYPE_SHORT4 ? 3 : 0, 1};
    }
    if (pre)
        t->half[0] = 2 / W, t->half[1] = -2 / H, t->half[2] = -1 + (1 - 2.f * (int)g->vp.X) / W, t->half[3] = 1 - (1 - 2.f * (int)g->vp.Y) / H;
    else
        t->half[0] = 1 / W, t->half[1] = -1 / H, t->half[2] = t->half[3] = 0;
    t->fog[0] = u2f(s[D3DRS_FOGSTART]), t->fog[1] = u2f(s[D3DRS_FOGEND]), t->fog[2] = u2f(s[D3DRS_FOGDENSITY]);
    rgba(s[D3DRS_FOGCOLOR], t->fogcolor), rgba(s[D3DRS_TEXTUREFACTOR], t->factor), rgba(s[D3DRS_AMBIENT], t->ambient);
    t->alpharef = (s[D3DRS_ALPHAREF] & 255) / 255.f;
    t->pointsize = u2f(s[D3DRS_POINTSIZE]), t->pointmin = u2f(s[D3DRS_POINTSIZE_MIN]), t->pointmax = u2f(s[D3DRS_POINTSIZE_MAX]);
    if (!(t->pointsize > 0 && t->pointsize < 1e6f))
        t->pointsize = 1; // also used to pass other things (ATOC, RESZ)
    if (!(t->pointmax > 0 && t->pointmax <= 511))
        t->pointmax = 511;
    if (!(t->pointmin >= 0 && t->pointmin <= t->pointmax))
        t->pointmin = 0;
    t->pointscale[0] = u2f(s[D3DRS_POINTSCALE_A]), t->pointscale[1] = u2f(s[D3DRS_POINTSCALE_B]), t->pointscale[2] = u2f(s[D3DRS_POINTSCALE_C]), t->pointscale[3] = s[D3DRS_POINTSCALEENABLE] ? H : 0;
    t->tween[0] = u2f(s[D3DRS_TWEENFACTOR]);
    vk->ps_major = (uint8_t)(g->ps ? g->ps->major : 0);
    vk->clips = s[D3DRS_CLIPPLANEENABLE] & 63;
    vk->pretransformed = (uint8_t)pre, vk->flat = pk->flat = s[D3DRS_SHADEMODE] == 1;
    pk->fogt = (uint8_t)(fog ? s[D3DRS_FOGTABLEMODE] & 3 : 0);
    vk->fogt = pk->fogt;
    vk->fogv = pk->fogv = (uint8_t)(fog && !pk->fogt ? (s[D3DRS_FOGVERTEXMODE] & 3 ? s[D3DRS_FOGVERTEXMODE] & 3 : 3) : 0);
    vk->rangefog = s[D3DRS_RANGEFOGENABLE] != 0, pk->wfog = (uint8_t)g->wfog;
    pk->alphafunc = (uint8_t)(s[D3DRS_ALPHATESTENABLE] && s[D3DRS_ALPHAFUNC] < 8 ? s[D3DRS_ALPHAFUNC] : 0);
    pk->targets = 0;
    for (int i = 0; i < 4; i++)
        pk->targets |= (g->d.rtv[i] != 0) << i;
    pk->sprites = s[D3DRS_POINTSPRITEENABLE] != 0;
    for (int i = 0; i < 8; i++) {
        const sf32 *c = g->ss[i];
        sf32 f = c[D3DDDITSS_TEXTURETRANSFORMFLAGS];
        for (int k = 0; k < 4; k++)
            t->bump[i][k] = u2f(c[D3DDDITSS_BUMPENVMAT00 + k]);
        t->bumplum[i][0] = u2f(c[D3DDDITSS_BUMPENVLSCALE]), t->bumplum[i][1] = u2f(c[D3DDDITSS_BUMPENVLOFFSET]);
        rgba(c[D3DDDITSS_CONSTANT], t->stageconstant[i]);
        pk->projected[i] = (uint8_t)(f & 256 ? f & 7 ? f & 7 : 4 : 0);
        static const uint8_t from[9] = {1, 2, 3, 26, 4, 5, 6, 27, 28};
        for (int k = 0; k < 9 && !(g->ps && vs); k++)
            vk->stage[i][k] = pk->stage[i][k] = (uint8_t)c[from[k]];
        if (!vs)
            vk->stage[i][9] = (uint8_t)c[11], vk->stage[i][10] = (uint8_t)(c[11] >> 16), vk->stage[i][11] = (uint8_t)(f & 7);
        if (!g->ps)
            pk->stage[i][9] = (uint8_t)c[11], pk->stage[i][10] = (uint8_t)(c[11] >> 16), pk->stage[i][11] = (uint8_t)(f & 7);
    }
    if (!vs) {
        vk->lighting = s[D3DRS_LIGHTING] != 0, vk->specular = s[D3DRS_SPECULARENABLE] != 0, vk->localviewer = s[D3DRS_LOCALVIEWER] != 0, vk->normalize = s[D3DRS_NORMALIZENORMALS] != 0;
        vk->colorvertex = s[D3DRS_COLORVERTEX] != 0, vk->blendw = (uint8_t)s[D3DRS_VERTEXBLEND], vk->indexed = s[D3DRS_INDEXEDVERTEXBLENDENABLE] != 0;
        vk->source[0] = (uint8_t)s[D3DRS_DIFFUSEMATERIALSOURCE], vk->source[1] = (uint8_t)s[D3DRS_SPECULARMATERIALSOURCE], vk->source[2] = (uint8_t)s[D3DRS_AMBIENTMATERIALSOURCE], vk->source[3] = (uint8_t)s[D3DRS_EMISSIVEMATERIALSOURCE];
        memcpy(t->world, g->world, sizeof t->world);
        int n = 0;
        for (int i = 0; i < 64 && n < 8; i++)
            if (g->lit[i]) {
                const D3DDDI_LIGHT *l = &g->light[i];
                float (*o)[4] = t->light[n++];
                memcpy(o[0], &l->Diffuse, 16), memcpy(o[1], &l->Specular, 16), memcpy(o[2], &l->Ambient, 16), memcpy(o[3], &l->Position, 12), memcpy(o[4], &l->Direction, 12);
                o[5][0] = l->Range, o[5][1] = l->Falloff, o[5][2] = l->Theta, o[5][3] = l->Phi;
                o[6][0] = l->Attenuation0, o[6][1] = l->Attenuation1, o[6][2] = l->Attenuation2, o[6][3] = (float)l->Type;
            }
        vk->nlights = (uint8_t)n;
    } else
        vk->lighting = vk->nlights = 0;
    pk->specular = s[D3DRS_SPECULARENABLE] != 0;
    g->want.shader[0] = vs ? vs->id : 0, g->want.shader[1] = g->ps ? g->ps->id : 0;
}
static void view9(Dev9 *g) {
    sf32 w[7] = {1, f2u((float)(int)g->vp.X), f2u((float)(int)g->vp.Y), f2u((float)g->vp.Width), f2u((float)g->vp.Height), f2u(g->zr.MinZ), f2u(g->zr.MaxZ)};
    float bias = u2f(g->rs[D3DRS_DEPTHBIAS]); // moves the range: exact, where Metal's bias for depths in floating point is not
    if (g->decl && g->decl->pre)
        w[5] = 0, w[6] = f2u(1);
    if (bias > -2 && bias < 2 && bias != 0)
        w[5] = f2u(u2f(w[5]) + bias), w[6] = f2u(u2f(w[6]) + bias);
    if (differ(w, g->lastvp, 24) || w[6] != g->lastvp[6])
        memcpy(simple(&g->d, SFC_SET_VIEWPORT, 8), w, 28), memcpy(g->lastvp, w, 28);
    sf32 c[5] = {1, 0, 0, 16384, 16384};
    if (g->rs[D3DRS_SCISSORTESTENABLE])
        memcpy(c + 1, &g->sc, 16);
    if (differ(c, g->lastsc, 16) || c[4] != g->lastsc[4])
        memcpy(simple(&g->d, SFC_SET_SCISSOR, 6), c, 20), memcpy(g->lastsc, c, 20);
}
static void layout9(Dev9 *g) {
    static const unsigned char f[17] = {41, 16, 6, 2, 87, 30, 38, 14, 28, 37, 13, 35, 11, 24, 24, 34, 10};
    sf32 w[1 + 16 * 6] = {0};
    const Decl9 *d = g->decl;
    for (sf32 i = 0; d && i < d->n; i++) {
        const D3DDDIVERTEXELEMENT *e = &d->e[i];
        sf32 *p = w + 1 + i * 6, q = g->freq[e->Stream];
        p[0] = i, p[1] = e->Stream, p[2] = e->Offset, p[3] = f[e->Type];
        if (q >> 30 == 2)
            p[4] = 1, p[5] = q & 0x3fffffff ? q & 0x3fffffff : 1;
        w[0]++;
    }
    sf32 id = object9(g, SFC_LAYOUT, w, 1 + w[0] * 6);
    *simple(&g->d, SFC_SET_LAYOUT, 2) = id;
}
static sf32 ring9(Dev9 *g, const void *data, sf32 n) { // a place for data that is used once; ~0: none
    Dev *v = &g->d;
    if (n > RING)
        return ~0u;
    if (!g->ring.id) {
        g->ring.d = (SfDesc){.dim = 1, .width = RING, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 3}, g->ring.size = RING;
        announce(v, &g->ring);
    }
    int first = g->ringpos + n + 16 > RING;
    if (first)
        g->ringpos = 0;
    sf32 at = g->ringpos;
    send_buffer(v, &g->ring, at, n, data, first ? SFU_DISCARD : SFU_NOOVERWRITE);
    g->ringpos = at + n + 15 & ~15u;
    return at;
}
static sf32 vertices9(sf32 type, sf32 n) { return type == 1 ? n : type == 2 ? 2 * n : type == 3 ? n + 1 : type == 4 ? 3 * n : n + 2; }
static void draw9(Dev9 *g, sf32 type, sf32 prims, int indexed, int base, sf32 first, sf32 min, sf32 count, sf32 start, int um) {
    say(&g->d, "sfum9: draw %d, %d, indexed %d, ", type, prims, indexed), say(&g->d, "first %d, min %d, count %d\n", first, min, count);
    // base: vertex of index 0; first: vertex; min, count: the vertices that are used; start: byte of the first index
    Dev *v = &g->d;
    if (type < 1 || type > 6 || !prims || prims > 1 << 24)
        return;
    if (g->dirty) {
        int d = g->dirty;
        g->dirty = 0;
        if (d & TARGETS)
            targets9(g);
        if (d & TEXTURES)
            textures9(g);
        if (d & (STATES | TARGETS | TEXTURES))
            states9(g);
        if (d & (VIEWPORT | STATES))
            view9(g);
        if (d & INPUTS)
            layout9(g);
        if (!g->sent)
            set9(g, 0, sizeof(Sf9Shadow) / 4), g->sent = 1;
        else
            set9(g, AT9(st), sizeof(Sf9Shadow) / 4 - AT9(st));
    }
    sf32 inst = 1, n = vertices9(type, prims), vb[16 * 3] = {0}, top = 0, used = 0;
    if (indexed && g->freq[0] >> 30 == 1 && g->freq[0] & 0x3fffffff)
        inst = g->freq[0] & 0x3fffffff;
    for (sf32 i = 0; g->decl && i < g->decl->n; i++)
        used |= 1u << g->decl->e[i].Stream;
    int shift = 0;
    if (!indexed)
        min = first, count = n;
    for (sf32 i = 0; i < 16; i++) {
        if (!(used >> i & 1))
            continue;
        top = i + 1;
        const R9 *x = g->vb[i];
        const char *um = g->um[i];
        if (x && x->sys) // also in the program's memory
            um = (const char *)x->sub[0].mem + g->vboff[i];
        if (um) { // only what is used goes over
            sf32 step = g->freq[i] >> 30 == 2, lo = step ? 0 : min + base, k = step ? inst : count, at;
            sf64 from = (sf64)lo * g->stride[i], bytes = (sf64)k * g->stride[i];
            if (x) { // never past its end
                sf64 left = x->sub[0].w;
                if (from + g->vboff[i] >= left)
                    return;
                left -= from + g->vboff[i];
                bytes = bytes < left ? bytes : left;
            }
            if (bytes > RING)
                return;
            at = ring9(g, um + from, (sf32)bytes);
            if (at == ~0u)
                return;
            vb[i * 3] = g->ring.id, vb[i * 3 + 1] = g->stride[i], vb[i * 3 + 2] = at;
            if (!step)
                shift = -(int)lo;
        } else if (x)
            vb[i * 3] = g->vb[i]->r[0].id, vb[i * 3 + 1] = g->stride[i], vb[i * 3 + 2] = g->vboff[i];
    }
    sf32 ib = 0, ibs = 0, ibo = 0, fi = 0;
    if (indexed && !um && g->ib && g->ib->sys) {
        if (start >= g->ib->sub[0].w || n > (g->ib->sub[0].w - start) / (g->ibsize ? g->ibsize : 2))
            return;
        um = 2;
    }
    const void *cpu = um == 2 ? (const char *)g->ib->sub[0].mem + start : um ? (const char *)g->uib + start : g->ib && g->ib->r[0].mem && start < g->ib->r[0].size ? g->ib->r[0].mem + start : 0;
    if (indexed) {
        ibs = um == 1 ? g->uibsize : g->ibsize;
        if (type == 6) { // Metal has no fans
            sf32 m = prims * 3, at;
            if (!cpu || (!um && n * ibs > g->ib->r[0].size - start))
                return;
            sf32 *t = get(m * 4);
            if (!t)
                return;
#define IX(k) (ibs == 2 ? ((const unsigned short *)cpu)[k] : ((const sf32 *)cpu)[k])
            for (sf32 i = 0; i < prims; i++)
                t[i * 3] = IX(i + 1), t[i * 3 + 1] = IX(i + 2), t[i * 3 + 2] = IX(0);
            at = ring9(g, t, m * 4);
            put(t);
            if (at == ~0u)
                return;
            ib = g->ring.id, ibs = 4, ibo = at, n = m;
        } else if (um) {
            ibo = ring9(g, cpu, n * ibs + 3 & ~3u);
            if (ibo == ~0u)
                return;
            ib = g->ring.id;
        } else if (g->ib && !g->ib->sys)
            ib = g->ib->r[0].id, fi = start / (ibs ? ibs : 2);
        else
            return;
        base += shift;
    } else if (type == 6) {
        if (g->fan < prims) {
            sf32 m = prims < 1024 ? 1024 : prims * 2, *t = get((size_t)m * 12);
            if (!t)
                return;
            for (sf32 i = 0; i < m; i++)
                t[i * 3] = i + 1, t[i * 3 + 1] = i + 2;
            if (g->fans.id)
                drop_id(v, g->fans.id);
            g->fans.d = (SfDesc){.dim = 1, .width = m * 12, .height = 1, .depth = 1, .mips = 1, .array = 1, .samples = 1, .bind = 2}, g->fans.size = m * 12;
            announce(v, &g->fans);
            send_buffer(v, &g->fans, 0, m * 12, t, 0);
            put(t);
            g->fan = m;
        }
        ib = g->fans.id, ibs = 4, n = prims * 3, base = (int)first + shift, indexed = 1;
    } else
        first += shift;
    if (top) {
        sf32 *p = simple(v, SFC_SET_VB, 3 + top * 3);
        p[0] = 0, p[1] = top;
        memcpy(p + 2, vb, top * 12);
    }
    if (ib) {
        sf32 *p = simple(v, SFC_SET_IB, 4);
        p[0] = ib, p[1] = ibs == 4 ? 42 : 57, p[2] = ibo;
    }
    type = type == 6 ? 4 : type;
    if (g->topo != type)
        *simple(v, SFC_SET_TOPOLOGY, 2) = g->topo = type;
    bound(v, 6, 0);
    if (indexed) {
        sf32 *p = cmd(v, SFC_DRAW_INDEXED, 6);
        p[0] = n, p[1] = inst, p[2] = fi, p[3] = base, p[4] = 0;
    } else {
        sf32 *p = cmd(v, SFC_DRAW, 5);
        p[0] = n, p[1] = inst, p[2] = first, p[3] = 0;
    }
}
static HRESULT APIENTRY draw_9(HANDLE h, const D3DDDIARG_DRAWPRIMITIVE *a, const UINT *edge) {
    draw9(D9(h), a->PrimitiveType, a->PrimitiveCount, 0, 0, a->VStart, 0, 0, 0, 0);
    return S_OK;
}
static HRESULT APIENTRY draw_indexed9(HANDLE h, const D3DDDIARG_DRAWINDEXEDPRIMITIVE *a) {
    draw9(D9(h), a->PrimitiveType, a->PrimitiveCount, 1, a->BaseVertexIndex, 0, a->MinIndex, a->NumVertices, a->StartIndex * (D9(h)->uib ? D9(h)->uibsize : D9(h)->ibsize), D9(h)->uib != 0);
    return S_OK;
}
static HRESULT APIENTRY draw2_9(HANDLE h, const D3DDDIARG_DRAWPRIMITIVE2 *a) {
    Dev9 *g = D9(h);
    const void *um = g->um[0];
    sf32 off = g->vboff[0];
    if (um)
        g->um[0] = (const char *)um + a->FirstVertexOffset;
    else
        g->vboff[0] += a->FirstVertexOffset;
    draw9(g, a->PrimitiveType, a->PrimitiveCount, 0, 0, 0, 0, 0, 0, 0);
    g->um[0] = um, g->vboff[0] = off;
    return S_OK;
}
static HRESULT APIENTRY draw_indexed2_9(HANDLE h, const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *a, UINT size, const void *ix, const UINT *edge) {
    Dev9 *g = D9(h);
    const void *um = g->um[0];
    sf32 off = g->vboff[0], st = g->stride[0] ? g->stride[0] : 1;
    int base = 0;
    if (um)
        g->um[0] = (const char *)um + a->BaseVertexOffset;
    else if (a->BaseVertexOffset % (int)st)
        g->vboff[0] += a->BaseVertexOffset;
    else
        base = a->BaseVertexOffset / (int)st;
    if (ix)
        g->uib = ix, g->uibsize = size;
    draw9(g, a->PrimitiveType, a->PrimitiveCount, 1, base, 0, a->MinIndex, a->NumVertices, a->StartIndexOffset, g->uib != 0);
    g->um[0] = um, g->vboff[0] = off;
    if (ix)
        g->uib = 0;
    return S_OK;
}
static HRESULT APIENTRY clear9(HANDLE h, const D3DDDIARG_CLEAR *a, UINT n, const RECT *r) {
    Dev9 *g = D9(h);
    Dev *v = &g->d;
    RECT all[32], vp = {(int)g->vp.X, (int)g->vp.Y, (int)(g->vp.X + g->vp.Width), (int)(g->vp.Y + g->vp.Height)};
    if (g->dirty & TARGETS)
        targets9(g), g->dirty = (g->dirty & ~TARGETS) | STATES;
    if (a->Flags & 8 /* D3DCLEAR_COMPUTERECTS */ || !n) { // ours to clip
        if (g->rs[D3DRS_SCISSORTESTENABLE]) {
            vp.left = max(vp.left, g->sc.left), vp.top = max(vp.top, g->sc.top), vp.right = min(vp.right, g->sc.right), vp.bottom = min(vp.bottom, g->sc.bottom);
        }
        if (!n)
            all[0] = vp, n = 1;
        else {
            if (n > 32)
                n = 32;
            for (UINT i = 0; i < n; i++)
                all[i] = (RECT){max(vp.left, r[i].left), max(vp.top, r[i].top), min(vp.right, r[i].right), min(vp.bottom, r[i].bottom)};
        }
        r = all;
    }
    if (a->Flags & 1) {
        float c[4];
        rgba(a->FillColor, c);
        for (int i = 0; i < 4; i++)
            if (v->rtv[i])
                fill9(v, v->rtv[i], 0, (sf32 *)c, n, r);
    }
    if (a->Flags & 6 && v->dsv) {
        sf32 c[4] = {f2u(a->FillDepth), a->FillStencil & 255};
        fill9(v, v->dsv, (a->Flags & 2 ? 1 : 0) | (a->Flags & 4 ? 2 : 0), c, n, r);
    }
    return S_OK;
}
static HRESULT APIENTRY flush9(HANDLE h) { flush(&D9(h)->d); return S_OK; }
static HRESULT APIENTRY present9(HANDLE h, const D3DDDIARG_PRESENT *a) {
    Dev *v = &D9(h)->d;
    R9 *s = a->hSrcResource, *d = a->hDstResource;
    D3DDDICB_PRESENT c = {0};
    sf32 at;
    flush(v);
    if (!s || s->sys || a->SrcSubResourceIndex >= s->n || (d && (d->sys || a->DstSubResourceIndex >= d->n)))
        return E_INVALIDARG;
    c.hSrcAllocation = part(s, a->SrcSubResourceIndex, &at)->alloc;
    c.hDstAllocation = d ? part(d, a->DstSubResourceIndex, &at)->alloc : 0;
    if (!c.hSrcAllocation || (d && !c.hDstAllocation)) {
        say(v, "sfum9: missing present allocation, flags %x src %x dst %x\n", a->Flags.Value, c.hSrcAllocation, c.hDstAllocation);
        return E_INVALIDARG;
    }
    c.hContext = v->context;
    HRESULT e = v->cb.pfnPresentCb(v->rt.handle, &c);
    say(v, "sfum9: present %x, flags %x, allocation %x\n", e, a->Flags.Value, c.hSrcAllocation);
    return e;
}
static HRESULT APIENTRY display_mode9(HANDLE h, const D3DDDIARG_SETDISPLAYMODE *a) {
    Dev *v = &D9(h)->d;
    D3DDDICB_SETDISPLAYMODE m = {0};
    sf32 at;
    say(v, "sfum9: display mode, resource %x sub %d\n", (unsigned)(UINT_PTR)a->hResource, a->SubResourceIndex);
    m.hPrimaryAllocation = part(a->hResource, a->SubResourceIndex, &at)->alloc;
    flush(v);
    return v->cb.pfnSetDisplayModeCb(v->rt.handle, &m);
}

/* ---- queries ---- */
static HRESULT APIENTRY create_query9(HANDLE h, D3DDDIARG_CREATEQUERY *a) {
    static const int kind[5] = {0, 1, 2, 3, 3};
    if (a->QueryType != 4 && (a->QueryType < 8 || a->QueryType > 12))
        return E_NOTIMPL;
    Q9 *q = get(sizeof *q);
    if (!q)
        return E_OUTOFMEMORY;
    q->type = a->QueryType;
    if (q->type != 4) {
        q->q.id = new_id(&D9(h)->d), q->q.kind = kind[q->type - 8];
        sf32 *p = simple(&D9(h)->d, SFC_QUERY, 3);
        p[0] = q->q.id, p[1] = q->q.kind;
    }
    a->hQuery = q;
    return S_OK;
}
static HRESULT APIENTRY destroy_query9(HANDLE h, HANDLE o) {
    Q9 *q = o;
    D3D10DDI_HDEVICE d = {h};
    D3D10DDI_HQUERY k = {&q->q};
    if (q->type != 4)
        destroy_query(d, k);
    put(q);
    return S_OK;
}
static HRESULT APIENTRY issue_query9(HANDLE h, const D3DDDIARG_ISSUEQUERY *a) {
    Q9 *q = a->hQuery;
    D3D10DDI_HDEVICE d = {h};
    D3D10DDI_HQUERY k = {&q->q};
    if (q->type == 4)
        return S_OK;
    if (a->Flags.Begin && q->q.kind != 0)
        query_begin(d, k);
    if (a->Flags.End) {
        if (q->type == D3DDDIQUERYTYPE_TIMESTAMPFREQ)
            query_begin(d, k);
        query_end(d, k), q->issued = 1;
    }
    return S_OK;
}
static HRESULT APIENTRY query_data9(HANDLE h, const D3DDDIARG_GETQUERYDATA *a) {
    Dev *v = &D9(h)->d;
    Q9 *q = a->hQuery;
    D3DDDICB_LOCKFLAGS f = {0};
    sf64 *r;
    sf32 *o = a->pData;
    if (q->type == 4) {
        o[0] = MAKEFOURCC('C', 'A', 'C', 'H'), o[1] = o[2] = o[3] = 0;
        return S_OK;
    }
    if (!q->q.box)
        return S_FALSE;
    f.ReadOnly = f.DonotWait = f.LockEntire = 1;
    if (lock(v, q->q.box, f, (void **)&r) < 0)
        return S_FALSE;
    switch ((int)q->type) {
    case D3DDDIQUERYTYPE_EVENT: o[0] = 1; break;
    case D3DDDIQUERYTYPE_OCCLUSION: o[0] = r[0] >> 32 ? ~0u : (sf32)r[0]; break;
    case D3DDDIQUERYTYPE_TIMESTAMP: case D3DDDIQUERYTYPE_TIMESTAMPFREQ: memcpy(o, r, 8); break;
    case D3DDDIQUERYTYPE_TIMESTAMPDISJOINT: o[0] = 0; break;
    }
    unlock(v, q->q.box);
    return S_OK;
}

/* ---- the device ---- */
static HRESULT APIENTRY ok2(HANDLE h, const void *a) { return S_OK; }
static HRESULT APIENTRY no2(HANDLE h, void *a) { return E_NOTIMPL; }
static HRESULT APIENTRY ok3(HANDLE h, const void *a, const void *b) { return S_OK; }
static HRESULT APIENTRY no4(HANDLE h, UINT a, void *b, UINT c) { return E_NOTIMPL; }
static HRESULT APIENTRY patch9(HANDLE h, const void *a, const void *b, const FLOAT *c) { return E_NOTIMPL; }
static HRESULT APIENTRY residency9(HANDLE h, const D3DDDIARG_QUERYRESOURCERESIDENCY *a) { return S_OK; }
static HRESULT APIENTRY destroy_device9(HANDLE h) {
    Dev9 *g = D9(h);
    Dev *v = &g->d;
    say(v, "sfum9: end of a device\n");
#ifdef SAY
    if (last_dev == v)
        last_dev = 0;
#endif
    flush(v);
    D3DDDICB_DESTROYCONTEXT c = {.hContext = v->context};
    v->cb.pfnDestroyContextCb(v->rt.handle, &c);
    put(v->freeid);
    put(g);
    return S_OK;
}
static void defaults9(Dev9 *g) { // the runtime sets most of them itself
    static const struct { short s; sf32 v; } r[] = {
        {D3DRS_ZENABLE, 1}, {D3DRS_FILLMODE, 3}, {D3DRS_SHADEMODE, 2}, {D3DRS_ZWRITEENABLE, 1}, {D3DRS_SRCBLEND, 2}, {D3DRS_DESTBLEND, 1}, {D3DRS_CULLMODE, 3}, {D3DRS_ZFUNC, 4}, {D3DRS_ALPHAFUNC, 8},
        {D3DRS_FOGEND, 0x3f800000}, {D3DRS_FOGDENSITY, 0x3f800000}, {D3DRS_STENCILFAIL, 1}, {D3DRS_STENCILZFAIL, 1}, {D3DRS_STENCILPASS, 1}, {D3DRS_STENCILFUNC, 8}, {D3DRS_STENCILMASK, ~0u}, {D3DRS_STENCILWRITEMASK, ~0u},
        {D3DRS_TEXTUREFACTOR, ~0u}, {D3DRS_CLIPPING, 1}, {D3DRS_LIGHTING, 1}, {D3DRS_COLORVERTEX, 1}, {D3DRS_LOCALVIEWER, 1}, {D3DRS_DIFFUSEMATERIALSOURCE, 1}, {D3DRS_SPECULARMATERIALSOURCE, 2},
        {D3DRS_POINTSIZE, 0x3f800000}, {D3DRS_POINTSIZE_MIN, 0x3f800000}, {D3DRS_POINTSIZE_MAX, 0x43ff8000}, {D3DRS_POINTSCALE_A, 0x3f800000}, {D3DRS_MULTISAMPLEANTIALIAS, 1}, {D3DRS_MULTISAMPLEMASK, ~0u},
        {D3DRS_COLORWRITEENABLE, 15}, {D3DRS_COLORWRITEENABLE1, 15}, {D3DRS_COLORWRITEENABLE2, 15}, {D3DRS_COLORWRITEENABLE3, 15}, {D3DRS_BLENDOP, 1}, {D3DRS_BLENDOPALPHA, 1}, {D3DRS_SRCBLENDALPHA, 2}, {D3DRS_DESTBLENDALPHA, 1},
        {D3DRS_CCW_STENCILFAIL, 1}, {D3DRS_CCW_STENCILZFAIL, 1}, {D3DRS_CCW_STENCILPASS, 1}, {D3DRS_CCW_STENCILFUNC, 8}, {D3DRS_BLENDFACTOR, ~0u}};
    for (size_t i = 0; i < sizeof r / sizeof *r; i++)
        g->rs[r[i].s] = r[i].v;
    for (int i = 0; i < 20; i++) {
        sf32 *s = g->ss[i];
        s[1] = i ? 1 : 4, s[2] = 2, s[3] = 1, s[4] = i ? 1 : 2, s[5] = 2, s[6] = 1, s[11] = i < 8 ? i : 0, s[13] = s[14] = s[25] = 1, s[16] = s[17] = 1, s[21] = 1, s[26] = s[27] = s[28] = 1;
    }
    for (int i = 0; i < 16; i++)
        g->freq[i] = 1;
    for (int k = 0; k < 256 + 10; k++) {
        float *m = k < 256 ? g->world[k] : matrix9(g, k < 258 ? k - 254 : k - 242);
        for (int i = 0; i < 4; i++)
            m[i * 5] = 1;
    }
    g->zr.MaxZ = 1;
}
static const D3DDDI_DEVICEFUNCS funcs9 = {
    .pfnSetRenderState = render_state9, .pfnUpdateWInfo = w_info9, .pfnValidateDevice = validate9, .pfnSetTextureStageState = stage_state9, .pfnSetTexture = set_texture9, .pfnSetPixelShader = set_ps9,
    .pfnSetPixelShaderConst = ps_f9, .pfnSetStreamSourceUm = stream_um9, .pfnSetIndices = indices9, .pfnSetIndicesUm = indices_um9, .pfnDrawPrimitive = draw_9, .pfnDrawIndexedPrimitive = draw_indexed9,
    .pfnDrawRectPatch = (PFND3DDDI_DRAWRECTPATCH)patch9, .pfnDrawTriPatch = (PFND3DDDI_DRAWTRIPATCH)patch9, .pfnDrawPrimitive2 = draw2_9, .pfnDrawIndexedPrimitive2 = draw_indexed2_9, .pfnVolBlt = vol_blt9, .pfnBufBlt = buf_blt9, .pfnTexBlt = tex_blt9,
    .pfnStateSet = (PFND3DDDI_STATESET)ok2, .pfnSetPriority = (PFND3DDDI_SETPRIORITY)ok2, .pfnClear = clear9, .pfnUpdatePalette = (PFND3DDDI_UPDATEPALETTE)ok3, .pfnSetPalette = (PFND3DDDI_SETPALETTE)ok2, .pfnSetVertexShaderConst = vs_f9,
    .pfnMultiplyTransform = multiply9, .pfnSetTransform = transform9, .pfnSetViewport = viewport9, .pfnSetZRange = zrange9, .pfnSetMaterial = material9, .pfnSetLight = light9, .pfnCreateLight = (PFND3DDDI_CREATELIGHT)ok2,
    .pfnDestroyLight = (PFND3DDDI_DESTROYLIGHT)ok2, .pfnSetClipPlane = plane9, .pfnGetInfo = (PFND3DDDI_GETINFO)no4, .pfnLock = lock9, .pfnUnlock = unlock9, .pfnCreateResource = create_resource9, .pfnDestroyResource = destroy_resource9,
    .pfnSetDisplayMode = display_mode9, .pfnPresent = present9, .pfnFlush = flush9, .pfnCreateVertexShaderFunc = create_vs9, .pfnDeleteVertexShaderFunc = delete_shader9, .pfnSetVertexShaderFunc = set_vs9,
    .pfnCreateVertexShaderDecl = create_decl9, .pfnDeleteVertexShaderDecl = delete_decl9, .pfnSetVertexShaderDecl = set_decl9, .pfnSetVertexShaderConstI = vs_i9, .pfnSetVertexShaderConstB = vs_b9, .pfnSetScissorRect = scissor9,
    .pfnSetStreamSource = stream9, .pfnSetStreamSourceFreq = freq9, .pfnBlt = blt9, .pfnColorFill = color_fill9, .pfnDepthFill = depth_fill9, .pfnCreateQuery = create_query9, .pfnDestroyQuery = destroy_query9,
    .pfnIssueQuery = issue_query9, .pfnGetQueryData = query_data9, .pfnSetRenderTarget = target9, .pfnSetDepthStencil = depth9, .pfnGenerateMipSubLevels = mips9, .pfnSetPixelShaderConstI = ps_i9, .pfnSetPixelShaderConstB = ps_b9,
    .pfnCreatePixelShader = create_ps9, .pfnDeletePixelShader = delete_shader9, .pfnDestroyDevice = destroy_device9, .pfnQueryResourceResidency = residency9, .pfnOpenResource = open_resource9,
};
static HRESULT APIENTRY create_device9(HANDLE h, D3DDDIARG_CREATEDEVICE *a) {
    early("sfum9: create_device interface %x version %x", a->Interface, a->Version);
    Dev9 *g = get(sizeof *g);
    if (!g)
        return E_OUTOFMEMORY;
    Dev *v = &g->d;
    v->cb = *a->pCallbacks, v->rt.handle = a->hDevice, v->adapter = h;
    v->batch = 1, v->fresh = 1;
    D3DDDICB_CREATECONTEXT c = {0};
    HRESULT e = v->cb.pfnCreateContextCb(v->rt.handle, &c);
    if (e < 0) {
        put(g);
        return e;
    }
    v->context = c.hContext;
    v->buf = c.pCommandBuffer, v->max = (c.CommandBufferSize - sizeof(SfHead) - REFS * sizeof(SfRef)) / 4;
    v->list = c.pAllocationList, v->listmax = c.AllocationListSize, v->patch = c.pPatchLocationList;
    a->pCommandBuffer = c.pCommandBuffer, a->CommandBufferSize = c.CommandBufferSize, a->pAllocationList = c.pAllocationList, a->AllocationListSize = c.AllocationListSize;
    a->pPatchLocationList = c.pPatchLocationList, a->PatchLocationListSize = c.PatchLocationListSize;
    g->dirty = EVERYTHING;
    memset(g->lastobj, 0xff, sizeof g->lastobj), memset(g->lasttex, 0xff, sizeof g->lasttex), memset(g->lastsamp, 0xff, sizeof g->lastsamp), memset(g->lastt, 0xff, sizeof g->lastt);
    memset(g->lastvp, 0xff, sizeof g->lastvp), memset(g->lastsc, 0xff, sizeof g->lastsc);
    defaults9(g);
    size_t n = offsetof(D3DDDI_DEVICEFUNCS, pfnGetPitch) / sizeof(void *); // later ones only where the runtime knows them
    for (size_t i = 0; i < n; i++) {
        size_t o = i * sizeof(void *);
        if (o >= offsetof(D3DDDI_DEVICEFUNCS, pfnLockAsync) && o <= offsetof(D3DDDI_DEVICEFUNCS, pfnRename)) {
            ((void **)a->pDeviceFuncs)[i] = 0;
            continue;
        }
#ifdef SF_VISTA // Vista's table ends here for Direct3D 9 too: what follows is Windows 7's
        if (o >= offsetof(D3DDDI_DEVICEFUNCS, pfnCreateVideoProcessor))
#else
        if (o >= offsetof(D3DDDI_DEVICEFUNCS, pfnCreateVideoProcessor) && a->Interface < 9)
#endif
            break;
        void *f = ((void *const *)&funcs9)[i];
        ((void **)a->pDeviceFuncs)[i] = f ? f : (void *)no2;
    }
    a->hDevice = g;
#ifdef SAY
    if (!last_dev)
        AddVectoredExceptionHandler(1, fault);
    last_dev = v;
#endif
    say(v, "sfum9: device, interface %x version %x flags %x\n", a->Interface, a->Version, a->Flags.Value);
    return S_OK;
}
static void caps9(D3DCAPS9 *c, size_t n) {
    D3DCAPS9 x = {0};
    // What Microsoft's software renderer says too, as the runtime refuses some combinations; fewer clip planes, and Metal's limits
    x.DeviceType = D3DDEVTYPE_HAL, x.Caps = 0x20000, x.Caps2 = 0xe0000000, x.Caps3 = 0x3a0, x.PresentationIntervals = 0x8000000f;
    x.DevCaps = 0x1baff0, x.PrimitiveMiscCaps = 0x2eeff2, x.RasterCaps = 0xf732190, x.ZCmpCaps = x.AlphaCmpCaps = 255, x.SrcBlendCaps = x.DestBlendCaps = 0xffff, x.ShadeCaps = 0x84208, x.TextureCaps = 0x1ecc5;
    x.TextureFilterCaps = x.CubeTextureFilterCaps = x.VolumeTextureFilterCaps = 0x7030700, x.TextureAddressCaps = x.VolumeTextureAddressCaps = x.LineCaps = 63;
    x.MaxTextureWidth = x.MaxTextureHeight = 16384, x.MaxVolumeExtent = 2048, x.MaxTextureRepeat = x.MaxTextureAspectRatio = 8192, x.MaxAnisotropy = 16, x.MaxVertexW = 1e10f;
    x.GuardBandLeft = x.GuardBandTop = -1e8f, x.GuardBandRight = x.GuardBandBottom = 1e8f;
    x.StencilCaps = 0x1ff, x.FVFCaps = 0x100008, x.TextureOpCaps = 0x3ffffff, x.MaxTextureBlendStages = x.MaxSimultaneousTextures = 8, x.VertexProcessingCaps = 0x17b;
    x.MaxActiveLights = 8, x.MaxUserClipPlanes = 6, x.MaxVertexBlendMatrices = 4, x.MaxPointSize = 511, x.MaxPrimitiveCount = 0x7fffff, x.MaxVertexIndex = 0xffffff, x.MaxStreams = 16, x.MaxStreamStride = 255;
    x.VertexShaderVersion = D3DVS_VERSION(3, 0), x.MaxVertexShaderConst = 256, x.PixelShaderVersion = D3DPS_VERSION(3, 0), x.PixelShader1xMaxValue = 3.402823466e+38f;
    x.DevCaps2 = 0x7f & ~2 & ~4 & ~8 /* no N-patches or displacement maps */, x.MaxNpatchTessellationLevel = 1, x.NumberOfAdaptersInGroup = 1, x.DeclTypes = 0x3ff, x.NumSimultaneousRTs = 4, x.StretchRectFilterCaps = 0x3000300;
    x.VS20Caps = (D3DVSHADERCAPS2_0){1, 24, 32, 4}, x.PS20Caps = (D3DPSHADERCAPS2_0){31, 24, 32, 4, 512}, x.VertexTextureFilterCaps = 0x3030300;
    x.MaxVShaderInstructionsExecuted = x.MaxPShaderInstructionsExecuted = ~0u, x.MaxVertexShader30InstructionSlots = x.MaxPixelShader30InstructionSlots = 32768;
#ifdef SF_VISTA // DDCAPS_BLT: without it Vista's Direct3D 9 makes no primary surface for a full-screen device, then sets the mode with a null one
    x.Caps |= 0x40;
#endif
#ifdef SF_WIN7 // full-screen gamma and a colour cursor, as Windows 7-era hardware drivers report
    x.Caps2 |= D3DCAPS2_FULLSCREENGAMMA, x.CursorCaps = D3DCURSORCAPS_COLOR;
#endif
    memcpy(c, &x, n < sizeof x ? n : sizeof x);
}
static HRESULT APIENTRY get_caps9(HANDLE h, const D3DDDIARG_GETCAPS *a) {
    sf32 *p = a->pData, n = a->DataSize;
    early("sfum9: caps %x size %x", a->Type, a->DataSize);
    static const sf32 queries[] = {4, 8, 9, 10, 11, 12};
    D3DCAPS9 c;
    switch ((int)a->Type) {
    case D3DDDICAPS_GETFORMATCOUNT: *p = NFMT; return S_OK;
    case D3DDDICAPS_GETFORMATDATA:
        for (sf32 i = 0; i < NFMT && (i + 1) * sizeof(FORMATOP) <= n; i++) {
            const Fmt9 *f = &formats9[i];
            FORMATOP *o = (FORMATOP *)p + i;
            *o = (FORMATOP){f->f9, f->ops};
            if (f->ops & (FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_ZSTENCIL) && f->dx != 2 && f->dx != 16 && f->dx != 41)
                o->BltMsTypes = 1 | 1 << 1 | 1 << 3; // multisample surfaces have no flip allocation
            if (f->ops & FORMATOP_PIXELSIZE)
                o->PrivateFormatBitCount = f->dx == 80 ? 4 : 8;
        }
        return S_OK;
    case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS: {
        DDIMULTISAMPLEQUALITYLEVELSDATA *q = a->pData;
        q->QualityLevels = q->MsType == 0 ? 0 : q->MsType == 1 ? 2 : q->MsType == 2 || q->MsType == 4 ? 1 : 0;
        return S_OK;
    }
    case D3DDDICAPS_GETD3DQUERYCOUNT: *p = sizeof queries / 4; return S_OK;
    case D3DDDICAPS_GETD3DQUERYDATA: memcpy(p, queries, n < sizeof queries ? n : sizeof queries); return S_OK;
    case D3DDDICAPS_GETD3D9CAPS: caps9(a->pData, n ? n : sizeof(D3DCAPS9)); return S_OK;
    case D3DDDICAPS_GETD3D8CAPS: caps9(&c, sizeof c); c.VertexShaderVersion = D3DVS_VERSION(1, 1), c.PixelShaderVersion = D3DPS_VERSION(1, 4); memcpy(p, &c, offsetof(D3DCAPS9, DevCaps2)); return S_OK;
    case D3DDDICAPS_GETD3D7CAPS: { // D3DHAL_D3DEXTENDEDCAPS
        sf32 w[34] = {sizeof w, 1, 16384, 1, 16384, 0, 0, 0, 0, 8192, 16384, 16, f2u(-32768), f2u(-32768), f2u(32768), f2u(32768), 0, 0x1ff, 8, 0x3ffffff, 8 | 8 << 16, 8, f2u(1e10f), 6 | 4 << 16, 0x3b};
        memcpy(p, w, n && n < 116 ? n : 116);
        p[0] = 116;
        return S_OK;
    }
    case D3DDDICAPS_GETD3D3CAPS: { // D3DHAL_GLOBALDRIVERDATA: a D3DDEVICEDESC_V1 inside
        caps9(&c, sizeof c);
        sf32 w[64] = {0}, *d = w + 1;
        sf32 prim[14] = {56, c.PrimitiveMiscCaps & 0x7f, c.RasterCaps & 0xffffff, 255, 0x1fff, 0x1fff, 255, c.ShadeCaps, c.TextureCaps & 0x7ff, 0x3f3f0700 | 63, 255, 31, 0, 0};
        d[0] = 0, d[1] = 0x7ff, d[2] = 2, d[3] = c.DevCaps, d[4] = 8, d[5] = 1, d[6] = 1, d[7] = 16, d[8] = 7, d[9] = 1, d[10] = 8;
        memcpy(d + 11, prim, 56), memcpy(d + 25, prim, 56);
        d[39] = 0x100 | 0x400, d[40] = 0x400 | 0x200, d[41] = 0, d[42] = 65536;
        d[0] = 43 * 4;
        sf32 size = sizeof(void *) == 8 ? 4 + 43 * 4 + 12 + 4 + 8 : 4 + 43 * 4 + 16;
        size = (size + sizeof(void *) - 1) & ~(sf32)(sizeof(void *) - 1);
        w[0] = size;
        memcpy(p, w, n && n < size ? n : size);
        return S_OK;
    }
    case D3DDDICAPS_DDRAW: memset(p, 0, sizeof(DDRAW_CAPS)); ((DDRAW_CAPS *)p)->Caps2 = DDRAW_CAPS2_FLIPNOVSYNC | DDRAW_CAPS2_DYNAMICTEXTURES; return S_OK;
    case D3DDDICAPS_DDRAW_MODE_SPECIFIC: memset(p, 0, n); return S_OK;
    case D3DDDICAPS_GETGAMMARAMPCAPS: *p = 1; return S_OK; // 256 * 3 of 16 bits
    case D3DDDICAPS_GET_ARCHITECTURE_INFO: case D3DDDICAPS_GETCONTENTPROTECTIONCAPS: case 50: // simple instancing support, in newer headers
    case D3DDDICAPS_GETDECODEGUIDCOUNT: case D3DDDICAPS_GETVIDEOPROCESSORDEVICEGUIDCOUNT: case D3DDDICAPS_GETEXTENSIONGUIDCOUNT:
        memset(p, 0, n ? n : 4);
        return S_OK;
    }
    if (p && n)
        memset(p, 0, n);
    early("sfum9: no answer to caps %x", a->Type, 0);
    return E_NOTIMPL;
}
static HRESULT APIENTRY close_adapter9(HANDLE h) { return S_OK; }
__declspec(dllexport) HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *a) {
    early("sfum9: OpenAdapter interface %x version %x", a->Interface, a->Version);
    pin();
    a->pAdapterFuncs->pfnGetCaps = get_caps9, a->pAdapterFuncs->pfnCreateDevice = create_device9, a->pAdapterFuncs->pfnCloseAdapter = close_adapter9;
    a->DriverVersion = a->Version < D3D_UMD_INTERFACE_VERSION ? a->Version : D3D_UMD_INTERFACE_VERSION;
    return S_OK;
}
