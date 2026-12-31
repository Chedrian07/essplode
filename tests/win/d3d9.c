// SPDX-License-Identifier: GPL-3.0-only
// Draws Direct3D 9 scenes and writes the pictures to COM1. cmp9.py compares those of a Windows with the driver with those of one without it, where Microsoft's software renderer draws.
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
int _fltused;
#pragma function(memcpy, memset)
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
void *memset(void *d, int v, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory"); return r; }
static HANDLE out;
static void print(const char *f, ...) {
    char b[1200];
    va_list a;
    __builtin_va_start(a, f);
    b[0] = b[1] = '@';
    int n = 2 + wvsprintfA(b + 2, f, a);
    b[n++] = '\r', b[n++] = '\n';
    DWORD w;
    WriteFile(out, b, n, &w, 0);
}
enum { W = 256, H = 256 };
typedef struct { IDirect3DDevice9 *d; IDirect3DSurface9 *rt, *ds, *sys; int hw; } G;
static HRESULT (WINAPI *compile)(const void *, SIZE_T, const char *, const D3D_SHADER_MACRO *, ID3DInclude *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **);
static HRESULT bad;
static const char *scene;
static int skip;
#define OK(x) do { HRESULT e_ = (x); if (e_ < 0 && !bad) { bad = e_; print("%s: line %d failed %x", scene, __LINE__, e_); } } while (0)
#define D(name, ...) IDirect3DDevice9_##name(g->d, ##__VA_ARGS__)
#define RS(s, v) D(SetRenderState, D3DRS_##s, v)
#define TS(i, s, v) D(SetTextureStageState, i, D3DTSS_##s, v)
#define SS(i, s, v) D(SetSamplerState, i, D3DSAMP_##s, v)
static DWORD fb(float f) { union { float f; DWORD u; } x = {f}; return x.u; }
static UINT seed, noise[1 << 16], smooth[1 << 16];
static UINT rnd(void) { return seed = seed * 1664525 + 1013904223, seed >> 8; }

typedef struct { float x, y, z; DWORD c; float u, v; } Vtx;
typedef struct { float x, y, z, w; DWORD c; float u, v; } Tl;
typedef struct { float x, y, z, nx, ny, nz; DWORD c; float u, v; } Lit;
enum { FVF = D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1, TL = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, LIT = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX1 };
static const Vtx full[4] = {{-1, 1, .5f, ~0u, 0, 0}, {1, 1, .5f, ~0u, 1, 0}, {-1, -1, .5f, ~0u, 0, 1}, {1, -1, .5f, ~0u, 1, 1}};

static void shaders(G *g, const char *s, const char *vt, const char *pt) { // v and p in one text
    ID3DBlob *b = 0, *e = 0;
    IDirect3DVertexShader9 *v = 0; IDirect3DPixelShader9 *p = 0;
    for (int i = 0; i < 2; i++) {
        const char *t = i ? pt : vt;
        if (!t) continue;
        HRESULT r = compile(s, lstrlenA(s), 0, 0, 0, i ? "ps" : "vs", t, 0x1000 /* backwards compatible */, 0, &b, &e);
        if (r < 0) { char m[900]; lstrcpynA(m, e ? ID3D10Blob_GetBufferPointer(e) : "?", 900); print("%s: compile %s: %s", scene, t, m); bad = r; return; }
        if (i) { OK(D(CreatePixelShader, ID3D10Blob_GetBufferPointer(b), &p)); D(SetPixelShader, p); }
        else { OK(D(CreateVertexShader, ID3D10Blob_GetBufferPointer(b), &v)); D(SetVertexShader, v); }
    }
}
static int is_bc(D3DFORMAT f) { return f == D3DFMT_DXT1 || f == D3DFMT_DXT3 || f == D3DFMT_DXT5; }
static IDirect3DTexture9 *tex(G *g, D3DFORMAT f, UINT w, UINT h, UINT mips, UINT bytes, D3DPOOL pool, const UINT *data) { // through the managed pool, or a lock of a dynamic one
    IDirect3DTexture9 *t = 0; D3DLOCKED_RECT r;
    OK(D(CreateTexture, w, h, mips, pool == D3DPOOL_DEFAULT ? D3DUSAGE_DYNAMIC : 0, f, pool, &t, 0)); if (bad) return 0;
    for (UINT m = 0; m < mips; m++) {
        UINT mw = w >> m ? w >> m : 1, mh = h >> m ? h >> m : 1;
        if (is_bc(f)) mw = (mw + 3) / 4, mh = (mh + 3) / 4;
        OK(IDirect3DTexture9_LockRect(t, m, &r, 0, 0)); if (bad) return 0;
        for (UINT y = 0; y < mh; y++) memcpy((char *)r.pBits + y * r.Pitch, (const char *)data + ((y * 1024 + m * 20000) & 0x3fc00), mw * bytes);
        OK(IDirect3DTexture9_UnlockRect(t, m));
    }
    return t;
}
static void quad(G *g) { OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, full, sizeof *full)); }
static void textured(G *g, IDirect3DTexture9 *t, int filter) {
    if (bad) return;
    D(SetTexture, 0, (IDirect3DBaseTexture9 *)t); SS(0, MINFILTER, filter); SS(0, MAGFILTER, filter); quad(g);
}
static void fill(Vtx *v, int n) {
    for (int i = 0; i < n; i++) v[i] = (Vtx){(rnd() % 2400) / 1000.f - 1.2f, (rnd() % 2400) / 1000.f - 1.2f, (rnd() % 1000) / 1000.f, rnd() | rnd() << 24, (rnd() % 100) / 50.f, (rnd() % 100) / 50.f};
}
static void matrix(D3DMATRIX *m, float a, float s, float x, float y, float z) { // turned about y a little, by a rational point of the circle
    float q = 1 + a * a, c = (1 - a * a) / q, n = 2 * a / q;
    memset(m, 0, sizeof *m);
    m->_11 = c * s, m->_13 = -n * s, m->_22 = s, m->_31 = n * s, m->_33 = c * s, m->_41 = x, m->_42 = y, m->_43 = z, m->_44 = 1;
}
static void camera(G *g) {
    D3DMATRIX m, p = {0};
    matrix(&m, .25f, 1, 0, 0, 4); D(SetTransform, D3DTS_WORLDMATRIX(0), &m);
    matrix(&m, 0, 1, 0, 0, 0); D(SetTransform, D3DTS_VIEW, &m);
    p._11 = p._22 = 2.5f, p._33 = 10 / 9.f, p._34 = 1, p._43 = -10 / 9.f; D(SetTransform, D3DTS_PROJECTION, &p);
}
static void ball(G *g) { // a dome of a grid; every normal of length 1
    static Lit v[17 * 17]; static WORD x[16 * 16 * 6];
    for (int j = 0; j < 17; j++) for (int i = 0; i < 17; i++) {
        float a = (i - 8) / 8.f, b = (j - 8) / 8.f, q = 1 + a * a + b * b; Lit *t = &v[j * 17 + i];
        *t = (Lit){2 * a / q, 2 * b / q, (a * a + b * b - 1) / q, 2 * a / q, 2 * b / q, (a * a + b * b - 1) / q, 0xff000000 | i * 15 << 16 | j * 15 << 8 | 128, i / 4.f, j / 4.f};
    }
    for (int j = 0, n = 0; j < 16; j++) for (int i = 0; i < 16; i++) { int k = j * 17 + i; x[n++] = k, x[n++] = k + 17, x[n++] = k + 1, x[n++] = k + 1, x[n++] = k + 17, x[n++] = k + 18; }
    OK(D(SetFVF, LIT)); OK(D(DrawIndexedPrimitiveUP, D3DPT_TRIANGLELIST, 0, 289, 512, x, D3DFMT_INDEX16, v, sizeof *v));
}
#define PASS "struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; }; struct O { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; };\nO vs(V i) { O o; o.p = i.p; o.c = i.c; o.t = i.t; return o; }\n"

/* ---- fixed functions ---- */
static void s_ff_up(G *g) { Vtx v[90]; fill(v, 90); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 30, v, sizeof *v)); }
static void s_tl(G *g) {
    Tl v[6] = {{10, 20, .5f, 1, 0xffff0000, 0, 0}, {100, 20, .5f, 1, 0xff00ff00, 1, 0}, {10, 90, .5f, 1, 0xff0000ff, 0, 1}, {120.5f, 100.5f, .2f, 1, ~0u, 0, 0}, {250, 120, .2f, .5f, 0xff808080, 1, 0}, {130, 250, .2f, 2, 0xff00ffff, 0, 1}};
    OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 2, v, sizeof *v));
}
static void s_tl_texture(G *g) { // the picture of every 2D game: pixels must come out one to one
    Tl v[4] = {{29.5f, 39.5f, 0, 1, ~0u, 0, 0}, {157.5f, 39.5f, 0, 1, ~0u, 1, 0}, {29.5f, 167.5f, 0, 1, ~0u, 0, 1}, {157.5f, 167.5f, 0, 1, ~0u, 1, 1}};
    IDirect3DTexture9 *t = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise); if (bad) return;
    D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 2); SS(0, MAGFILTER, 2); OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}
static void s_tl_tci(G *g) { // two sets of coordinates, swapped by TEXCOORDINDEX, and fog in the specular colour's alpha
    struct { float x, y, z, w; DWORD c, s; float t[4]; } v[4] = {{10, 10, .5f, 1, ~0u, 0xff000000, {0, 0, 1, 1}}, {240, 10, .5f, 1, ~0u, 0x80200000, {1, 0, 0, 1}}, {10, 240, .5f, .5f, ~0u, 0x40002000, {0, 1, 1, 0}}, {240, 240, .5f, 1, ~0u, 0, {1, 1, 0, 0}}};
    IDirect3DTexture9 *a = tex(g, D3DFMT_X8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_X8R8G8B8, 16, 16, 1, 4, D3DPOOL_MANAGED, noise); if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 2); SS(i, MAGFILTER, 2); TS(i, TEXCOORDINDEX, 1 - i); } TS(1, COLOROP, D3DTOP_ADDSIGNED); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT);
    RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff00a0ff); RS(SPECULARENABLE, 1); OK(D(SetFVF, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX2)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}
static void s_tl_rhw0(G *g) { Tl v[3] = {{10, 20, .5f, 0, 0xffff0000}, {200, 20, .5f, 0, 0xff00ff00}, {10, 190, .5f, 0, 0xff0000ff}}; OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 1, v, sizeof *v)); }
static void material(G *g) {
    D3DMATERIAL9 m = {{.8f, .7f, .6f, 1}, {.5f, .5f, .6f, 1}, {.5f, .6f, .9f, 1}, {.05f, 0, .05f, 0}, 12};
    D(SetMaterial, &m); RS(LIGHTING, 1); RS(AMBIENT, 0xff303040); RS(SPECULARENABLE, 1); RS(NORMALIZENORMALS, 1); RS(COLORVERTEX, 0);
}
static void s_light_dir(G *g) { D3DLIGHT9 l = {D3DLIGHT_DIRECTIONAL, {1, .9f, .8f, 1}, {1, 1, 1, 1}, {.1f, .1f, .1f, 1}}; l.Direction = (D3DVECTOR){.6f, -.4f, .7f}; camera(g); material(g); D(SetLight, 0, &l); D(LightEnable, 0, 1); ball(g); }
static void s_light_point(G *g) { D3DLIGHT9 l = {D3DLIGHT_POINT, {1, .9f, .8f, 1}, {1, 1, 1, 1}, {0}}; l.Position = (D3DVECTOR){1.5f, 1.5f, 1}; l.Range = 20, l.Attenuation0 = .3f, l.Attenuation1 = .2f; camera(g); material(g); D(SetLight, 2, &l); D(LightEnable, 2, 1); ball(g); }
static void s_light_spot(G *g) { D3DLIGHT9 l = {D3DLIGHT_SPOT, {1, 1, 1, 1}, {1, 1, 1, 1}, {0}}; l.Position = (D3DVECTOR){0, 0, 0}; l.Direction = (D3DVECTOR){.05f, .02f, 1}; l.Range = 20, l.Attenuation0 = 1, l.Falloff = 1, l.Theta = .2f, l.Phi = .4f; camera(g); material(g); D(SetLight, 0, &l); D(LightEnable, 0, 1); ball(g); }
static void s_light_vertex(G *g) { D3DLIGHT9 l = {D3DLIGHT_DIRECTIONAL, {1, 1, 1, 1}}; l.Direction = (D3DVECTOR){0, 0, 1}; camera(g); material(g); RS(COLORVERTEX, 1); D(SetLight, 0, &l); D(LightEnable, 0, 1); ball(g); }
static void s_ff_fog(G *g) { camera(g); RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff4080c0); RS(FOGTABLEMODE, D3DFOG_LINEAR); RS(FOGSTART, fb(3)); RS(FOGEND, fb(4.5f)); ball(g); }
static void s_ff_fogv(G *g) { camera(g); RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff4080c0); RS(FOGVERTEXMODE, D3DFOG_EXP2); RS(FOGDENSITY, fb(.25f)); ball(g); }
static void s_texgen(G *g) { IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth); camera(g); TS(0, TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACENORMAL); D3DMATRIX m = {0}; m._11 = m._22 = .5f, m._41 = m._42 = .5f, m._33 = m._44 = 1; D(SetTransform, D3DTS_TEXTURE0, &m); TS(0, TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2); D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 2); SS(0, MAGFILTER, 2); ball(g); }
static void s_stages(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 16, 16, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); RS(TEXTUREFACTOR, 0x80c04020);
    TS(0, COLOROP, D3DTOP_ADDSMOOTH); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, COLORARG2, D3DTA_TFACTOR);
    TS(1, COLOROP, D3DTOP_BLENDFACTORALPHA); TS(1, COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, TEXCOORDINDEX, 0); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    TS(2, COLOROP, D3DTOP_MULTIPLYADD); TS(2, COLORARG0, D3DTA_CURRENT); TS(2, COLORARG1, D3DTA_CURRENT); TS(2, COLORARG2, D3DTA_DIFFUSE | D3DTA_ALPHAREPLICATE);
    textured(g, a, 1);
}
static void s_alphatest(G *g) { RS(ALPHATESTENABLE, 1); RS(ALPHAREF, 100); RS(ALPHAFUNC, D3DCMP_GREATER); s_ff_up(g); }
static void s_flat(G *g) { RS(SHADEMODE, D3DSHADE_FLAT); s_ff_up(g); }
static void s_fan(G *g) { Vtx v[12] = {{0, 0, .5f, ~0u}}; for (int i = 0; i < 11; i++) { float a = i / 5.f - 1, q = 1 + a * a; v[i + 1] = (Vtx){2 * a / q * .9f, (1 - a * a) / q * .9f, .5f, 0xff000000 | i * 23 << 16 | (255 - i * 20)}; } OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 10, v, sizeof *v)); }
static void s_fan_indexed(G *g) { Vtx v[6] = {{0}, {-.8f, -.8f, .5f, 0xffff0000}, {-.7f, .8f, .5f, 0xff00ff00}, {.8f, .7f, .5f, 0xff0000ff}, {.6f, -.9f, .5f, ~0u}}; WORD x[4] = {1, 2, 3, 4}; OK(D(SetFVF, FVF)); OK(D(DrawIndexedPrimitiveUP, D3DPT_TRIANGLEFAN, 1, 4, 2, x, D3DFMT_INDEX16, v, sizeof *v)); }
static void s_points(G *g) { Vtx v[60]; fill(v, 60); RS(POINTSIZE, fb(9)); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_POINTLIST, 60, v, sizeof *v)); }
static void s_sprites(G *g) { Vtx v[40]; fill(v, 40); RS(POINTSIZE, fb(32)); RS(POINTSPRITEENABLE, 1); D(SetTexture, 0, (void *)tex(g, D3DFMT_X8R8G8B8, 16, 16, 1, 4, D3DPOOL_MANAGED, noise)); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_POINTLIST, 40, v, sizeof *v)); }
static void s_lines(G *g) { Vtx v[80]; fill(v, 80); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_LINELIST, 40, v, sizeof *v)); }
static void s_clipplane(G *g) { float p[4] = {.5f, 1, 0, .1f}; D(SetClipPlane, 0, p); RS(CLIPPLANEENABLE, 1); s_ff_up(g); }

/* ---- shaders ---- */
static void s_vs20(G *g) { shaders(g, "float4 k : register(c5); float4 m : register(c3);\nstruct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; }; struct O { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; };\nO vs(V i) { O o; o.p = i.p * float4(k.xy, 1, 1); o.c = i.c; o.t = i.t * k.z; return o; } float4 ps(O i) : COLOR { return i.c * m + float4(frac(i.t), 0, 0) * 0.5; }", "vs_2_0", "ps_2_0"); float k[4] = {.8f, .7f, 2, 0}, m[4] = {.5f, .6f, .7f, 1}; D(SetVertexShaderConstantF, 5, k, 1); D(SetPixelShaderConstantF, 3, m, 1); Vtx v[90]; fill(v, 90); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 30, v, sizeof *v)); }
static void s_vs11(G *g) { shaders(g, PASS, "vs_1_1", 0); s_ff_up(g); }
static void s_sm3(G *g) { shaders(g, "float4 a[8] : register(c10); int n : register(i0); bool b : register(b1);\nstruct O { float4 p : POSITION; float4 c : TEXCOORD3; float2 t : TEXCOORD0; };\nO vs(float4 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) { O o; o.p = p; o.c = 0; for (int i = 0; i < n; i++) o.c += a[i] * (i + 1) * 0.1; if (b) o.c.b = 1 - o.c.b; o.t = t; return o; }\n"
    "float4 ps(O i, float2 v : VPOS, float f : VFACE) : COLOR { float4 r = i.c; r.r += (fmod(v.x, 16) < 8) * 0.2; if (i.t.x * i.t.x + i.t.y * i.t.y > 0.7) r.g = f > 0 ? 1 : 0; return r; }", "vs_3_0", "ps_3_0"); float a[32]; int n[4] = {5, 0, 1, 0}; BOOL b = 1; for (int i = 0; i < 32; i++) a[i] = (i * 7 % 13) / 26.f; D(SetVertexShaderConstantF, 10, a, 8); D(SetVertexShaderConstantI, 0, n, 1); D(SetVertexShaderConstantB, 1, &b, 1); quad(g); }
static void s_gradient(G *g) { shaders(g, PASS "float4 ps(float2 t : TEXCOORD0) : COLOR { float2 q = t * t; return float4(abs(ddx(q)) * 60, abs(ddy(q.y)) * 60, 1); }", "vs_3_0", "ps_3_0"); quad(g); }
static void s_vs_fog(G *g) { shaders(g, "struct O { float4 p : POSITION; float4 c : COLOR0; float f : FOG; };\nO vs(float4 p : POSITION, float4 c : COLOR0) { O o; o.p = p; o.c = c; o.f = p.x * 0.5 + 0.5; return o; } float4 ps(float4 c : COLOR0) : COLOR { return c; }", "vs_2_0", "ps_2_0"); RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff20c040); s_ff_up(g); }
static void s_psonly(G *g) { shaders(g, "sampler s : register(s0); float4 ps(float4 c : COLOR0, float2 t : TEXCOORD0) : COLOR { return tex2D(s, t) * 0.5 + c * 0.5; }", 0, "ps_2_0"); camera(g); D(SetTexture, 0, (void *)tex(g, D3DFMT_X8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth)); SS(0, MINFILTER, 2); SS(0, MAGFILTER, 2); ball(g); }
static void s_vtexture(G *g) { IDirect3DTexture9 *t = tex(g, D3DFMT_A32B32G32R32F, 8, 8, 1, 16, D3DPOOL_MANAGED, (UINT *)full); D3DLOCKED_RECT r; if (bad) return; OK(IDirect3DTexture9_LockRect(t, 0, &r, 0, 0)); for (int y = 0; y < 8; y++) for (int x = 0; x < 32; x++) ((float *)((char *)r.pBits + y * r.Pitch))[x] = ((x * 5 + y * 3) % 11) / 11.f; IDirect3DTexture9_UnlockRect(t, 0);
    shaders(g, "sampler s : register(s0);\nstruct O { float4 p : POSITION; float4 c : COLOR0; }; O vs(float4 p : POSITION, float2 t : TEXCOORD0) { O o; o.p = p * float4(0.8, 0.8, 1, 1); o.c = tex2Dlod(s, float4(t * 0.9 + 0.05, 0, 0)); return o; } float4 ps(float4 c : COLOR0) : COLOR { return c; }", "vs_3_0", "ps_3_0"); D(SetTexture, D3DVERTEXTEXTURESAMPLER0, (void *)t); quad(g); }

/* ---- vertices and buffers ---- */
static void s_buffers(G *g) {
    IDirect3DVertexBuffer9 *v = 0; IDirect3DIndexBuffer9 *x = 0; Vtx *p; WORD *q; Vtx a[96]; fill(a, 96);
    OK(D(CreateVertexBuffer, 100 * sizeof(Vtx), 0, FVF, D3DPOOL_MANAGED, &v, 0)); OK(D(CreateIndexBuffer, 200, 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &x, 0)); if (bad) return;
    OK(IDirect3DVertexBuffer9_Lock(v, 4 * sizeof(Vtx), 96 * sizeof(Vtx), (void **)&p, 0)); if (bad) return; memcpy(p, a, sizeof a); IDirect3DVertexBuffer9_Unlock(v);
    OK(IDirect3DIndexBuffer9_Lock(x, 0, 0, (void **)&q, 0)); if (bad) return; for (int i = 0; i < 100; i++) q[i] = (i * 7) % 90; IDirect3DIndexBuffer9_Unlock(x);
    OK(IDirect3DIndexBuffer9_Lock(x, 20, 20, (void **)&q, 0)); if (bad) return; for (int i = 0; i < 10; i++) q[i] = i + 3; IDirect3DIndexBuffer9_Unlock(x);
    D(SetFVF, FVF); OK(D(SetStreamSource, 0, v, 2 * sizeof(Vtx), sizeof(Vtx))); OK(D(SetIndices, x)); OK(D(DrawIndexedPrimitive, D3DPT_TRIANGLELIST, 3, 0, 91, 6, 28)); OK(D(DrawPrimitive, D3DPT_TRIANGLESTRIP, 60, 10));
}
static void s_dynamic(G *g) { // one buffer, filled piece by piece as games do
    IDirect3DVertexBuffer9 *v = 0; Vtx *p; OK(D(CreateVertexBuffer, 60 * sizeof(Vtx), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, FVF, D3DPOOL_DEFAULT, &v, 0)); if (bad) return;
    D(SetFVF, FVF); D(SetStreamSource, 0, v, 0, sizeof(Vtx));
    for (int i = 0; i < 30; i++) { int at = i % 10 * 6; OK(IDirect3DVertexBuffer9_Lock(v, at * sizeof(Vtx), 6 * sizeof(Vtx), (void **)&p, at ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD)); if (bad) return; Vtx a[6]; fill(a, 6); memcpy(p, a, sizeof a); IDirect3DVertexBuffer9_Unlock(v); OK(D(DrawPrimitive, D3DPT_TRIANGLELIST, at, 2)); }
}
static void s_streams(G *g) { // two streams, packed types
    static const D3DVERTEXELEMENT9 e[] = {{0, 0, D3DDECLTYPE_SHORT4N, 0, D3DDECLUSAGE_POSITION, 0}, {1, 0, D3DDECLTYPE_UBYTE4, 0, D3DDECLUSAGE_TEXCOORD, 1}, {1, 4, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}, {1, 8, D3DDECLTYPE_FLOAT16_2, 0, D3DDECLUSAGE_TEXCOORD, 0}, {1, 12, D3DDECLTYPE_SHORT2, 0, D3DDECLUSAGE_TEXCOORD, 2}, {1, 16, D3DDECLTYPE_UBYTE4N, 0, D3DDECLUSAGE_COLOR, 1}, D3DDECL_END()};
    short p[90][4]; struct { BYTE a[4]; DWORD c; WORD h[2]; short s[2]; DWORD n; } q[90]; IDirect3DVertexDeclaration9 *d = 0; IDirect3DVertexBuffer9 *v[2] = {0}; void *m;
    for (int i = 0; i < 90; i++) { p[i][0] = rnd(), p[i][1] = rnd(), p[i][2] = rnd() & 0x7fff, p[i][3] = 0x7fff; q[i].a[0] = rnd(), q[i].a[1] = rnd(), q[i].a[2] = rnd(), q[i].a[3] = rnd(), q[i].c = rnd() | rnd() << 24, q[i].h[0] = 0x3800 + (rnd() & 0x3ff), q[i].h[1] = 0x3400, q[i].s[0] = rnd() % 200 - 100, q[i].s[1] = rnd() % 200, q[i].n = rnd(); }
    OK(D(CreateVertexDeclaration, e, &d)); OK(D(CreateVertexBuffer, sizeof p, 0, 0, D3DPOOL_MANAGED, &v[0], 0)); OK(D(CreateVertexBuffer, sizeof q, 0, 0, D3DPOOL_MANAGED, &v[1], 0)); if (bad) return;
    IDirect3DVertexBuffer9_Lock(v[0], 0, 0, &m, 0); memcpy(m, p, sizeof p); IDirect3DVertexBuffer9_Unlock(v[0]); IDirect3DVertexBuffer9_Lock(v[1], 0, 0, &m, 0); memcpy(m, q, sizeof q); IDirect3DVertexBuffer9_Unlock(v[1]);
    shaders(g, "struct O { float4 p : POSITION; float4 c : COLOR0; float4 d : TEXCOORD0; }; O vs(float4 p : POSITION, float4 c : COLOR0, float4 n : COLOR1, float2 t : TEXCOORD0, float4 b : TEXCOORD1, float4 s : TEXCOORD2) { O o; o.p = p; o.c = c * 0.3 + b.wxyz / 255 * 0.3 + n * 0.2; o.d = float4(t, s.xy / 200) * 0.3; return o; } float4 ps(float4 c : COLOR0, float4 d : TEXCOORD0) : COLOR { return c + d; }", "vs_2_0", "ps_2_0");
    D(SetVertexDeclaration, d); D(SetStreamSource, 0, v[0], 0, 8); D(SetStreamSource, 1, v[1], 0, 20); OK(D(DrawPrimitive, D3DPT_TRIANGLELIST, 0, 30)); D(SetStreamSource, 1, 0, 0, 0);
}
static void s_instances(G *g) {
    static const D3DVERTEXELEMENT9 e[] = {{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0}, {1, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1}, D3DDECL_END()};
    IDirect3DVertexDeclaration9 *d = 0; IDirect3DVertexBuffer9 *v[2] = {0}; IDirect3DIndexBuffer9 *x = 0; void *m; float q[100][4]; static const WORD ix[6] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 100; i++) q[i][0] = (i % 10) * .2f - .9f, q[i][1] = (i / 10) * .2f - .9f, q[i][2] = (i * 7 % 10) * .1f, q[i][3] = (i * 3 % 10) * .1f;
    OK(D(CreateVertexDeclaration, e, &d)); OK(D(CreateVertexBuffer, sizeof full, 0, 0, D3DPOOL_MANAGED, &v[0], 0)); OK(D(CreateVertexBuffer, sizeof q, 0, 0, D3DPOOL_MANAGED, &v[1], 0)); OK(D(CreateIndexBuffer, 12, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &x, 0)); if (bad) return;
    IDirect3DVertexBuffer9_Lock(v[0], 0, 0, &m, 0); memcpy(m, full, sizeof full); IDirect3DVertexBuffer9_Unlock(v[0]); IDirect3DVertexBuffer9_Lock(v[1], 0, 0, &m, 0); memcpy(m, q, sizeof q); IDirect3DVertexBuffer9_Unlock(v[1]); IDirect3DIndexBuffer9_Lock(x, 0, 0, &m, 0); memcpy(m, ix, 12); IDirect3DIndexBuffer9_Unlock(x);
    shaders(g, "struct O { float4 p : POSITION; float4 c : TEXCOORD0; }; O vs(float4 p : POSITION, float4 i : TEXCOORD1) { O o; o.p = float4(p.xy * 0.07 + i.xy, 0.5, 1); o.c = float4(i.zw, 0.5, 1); return o; } float4 ps(float4 c : TEXCOORD0) : COLOR { return c; }", "vs_3_0", "ps_3_0");
    D(SetVertexDeclaration, d); D(SetStreamSource, 0, v[0], 0, sizeof(Vtx)); D(SetStreamSource, 1, v[1], 0, 16); D(SetIndices, x); D(SetStreamSourceFreq, 0, D3DSTREAMSOURCE_INDEXEDDATA | 100); D(SetStreamSourceFreq, 1, D3DSTREAMSOURCE_INSTANCEDATA | 1); OK(D(DrawIndexedPrimitive, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2)); D(SetStreamSourceFreq, 0, 1); D(SetStreamSourceFreq, 1, 1); D(SetStreamSource, 1, 0, 0, 0);
}

/* ---- textures ---- */
#define T(name, f, bytes, data) static void s_##name(G *g) { textured(g, tex(g, f, 128, 128, 1, bytes, D3DPOOL_MANAGED, data), 1); }
T(t_argb, D3DFMT_A8R8G8B8, 4, noise) T(t_xrgb, D3DFMT_X8R8G8B8, 4, noise) T(t_565, D3DFMT_R5G6B5, 2, noise) T(t_1555, D3DFMT_A1R5G5B5, 2, noise) T(t_x1555, D3DFMT_X1R5G5B5, 2, noise) T(t_4444, D3DFMT_A4R4G4B4, 2, noise) T(t_a8, D3DFMT_A8, 1, noise) T(t_l8, D3DFMT_L8, 1, noise) T(t_a8l8, D3DFMT_A8L8, 2, noise) T(t_l16, D3DFMT_L16, 2, noise)
T(t_dxt1, D3DFMT_DXT1, 8, noise) T(t_dxt3, D3DFMT_DXT3, 16, noise) T(t_dxt5, D3DFMT_DXT5, 16, noise) T(t_abgr, D3DFMT_A8B8G8R8, 4, noise) T(t_1010102, D3DFMT_A2B10G10R10, 4, noise) T(t_g16r16, D3DFMT_G16R16, 4, noise) T(t_rgba16, D3DFMT_A16B16G16R16, 8, noise)
static void s_t_v8u8(G *g) { shaders(g, "sampler s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2D(s, t) * 0.5 + 0.5; }", 0, "ps_2_0"); textured(g, tex(g, D3DFMT_V8U8, 128, 128, 1, 2, D3DPOOL_MANAGED, noise), 1); }
static void s_t_linear(G *g) { textured(g, tex(g, D3DFMT_A8R8G8B8, 16, 16, 1, 4, D3DPOOL_MANAGED, noise), 2); }
static void s_t_mips(G *g) { IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 8, 4, D3DPOOL_MANAGED, noise); Tl v[4]; D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 1); SS(0, MIPFILTER, 1); D(SetFVF, TL); for (int m = 0; m < 5; m++) { float s = (float)(128 >> m), x = 256 - 2 * s - .5f, y = m * 30 - .5f; Tl q[4] = {{x, y, 0, 1, ~0u, 0, 0}, {x + s, y, 0, 1, ~0u, 1, 0}, {x, y + s, 0, 1, ~0u, 0, 1}, {x + s, y + s, 0, 1, ~0u, 1, 1}}; OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, q, sizeof *q)); } }
static void s_t_maxmip(G *g) { SS(0, MAXMIPLEVEL, 2); SS(0, MIPFILTER, 1); textured(g, tex(g, D3DFMT_X8R8G8B8, 128, 128, 8, 4, D3DPOOL_MANAGED, noise), 1); }
static void s_t_dynamic(G *g) { // pieces of a dynamic texture
    IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 1, 4, D3DPOOL_DEFAULT, smooth); D3DLOCKED_RECT r; if (bad) return;
    for (int i = 0; i < 8; i++) { RECT a = {i * 16, i * 13, i * 16 + 10, i * 13 + 20}; OK(IDirect3DTexture9_LockRect(t, 0, &r, &a, 0)); if (bad) return; for (int y = 0; y < 20; y++) memcpy((char *)r.pBits + y * r.Pitch, noise + y * 77 + i, 40); IDirect3DTexture9_UnlockRect(t, 0); if (i == 3) textured(g, t, 1); }
    D3DVIEWPORT9 v = {128, 128, 128, 128, 0, 1}; D(SetViewport, &v); textured(g, t, 1);
}
static void s_t_update(G *g) { // system memory to the default pool, whole and in part
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 64, 64, 7, 4, D3DPOOL_SYSTEMMEM, noise), *b = 0; IDirect3DSurface9 *s = 0, *d = 0; RECT r = {5, 6, 40, 30}; POINT p = {20, 33};
    OK(D(CreateTexture, 64, 64, 7, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &b, 0)); if (bad) return; OK(D(UpdateTexture, (void *)a, (void *)b)); IDirect3DTexture9_GetSurfaceLevel(a, 0, &s); IDirect3DTexture9_GetSurfaceLevel(b, 0, &d); OK(D(UpdateSurface, s, &r, d, &p)); textured(g, b, 1);
}
static void s_t_cube(G *g) {
    IDirect3DCubeTexture9 *t = 0; D3DLOCKED_RECT r; OK(D(CreateCubeTexture, 32, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &t, 0)); if (bad) return;
    for (int f = 0; f < 6; f++) { OK(IDirect3DCubeTexture9_LockRect(t, f, 0, &r, 0, 0)); if (bad) return; for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) ((UINT *)((char *)r.pBits + y * r.Pitch))[x] = (f * 40 + 20) << 16 | (x * 8) << 8 | y * 8; IDirect3DCubeTexture9_UnlockRect(t, f, 0); }
    shaders(g, PASS "samplerCUBE s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { float2 q = frac(t * 3) * 2 - 1; float k = floor(t.x * 3) + floor(t.y * 3) * 3; float3 d = k < 1 ? float3(1, q) : k < 2 ? float3(-1, q) : k < 3 ? float3(q.x, 1, q.y) : k < 4 ? float3(q.x, -1, q.y) : k < 5 ? float3(q, 1) : k < 6 ? float3(q, -1) : float3(q, 0.5); return texCUBE(s, d); }", "vs_3_0", "ps_3_0"); D(SetTexture, 0, (void *)t); quad(g);
}
static void s_t_volume(G *g) {
    IDirect3DVolumeTexture9 *t = 0; D3DLOCKED_BOX r; OK(D(CreateVolumeTexture, 16, 16, 8, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &t, 0)); if (bad) return; OK(IDirect3DVolumeTexture9_LockBox(t, 0, &r, 0, 0)); if (bad) return;
    for (int z = 0; z < 8; z++) for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) ((UINT *)((char *)r.pBits + z * r.SlicePitch + y * r.RowPitch))[x] = z * 30 << 16 | y * 15 << 8 | x * 15; IDirect3DVolumeTexture9_UnlockBox(t, 0);
    shaders(g, PASS "sampler3D s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex3D(s, float3(t, t.x)); }", "vs_2_0", "ps_2_0"); SS(0, MINFILTER, 2); SS(0, MAGFILTER, 2); D(SetTexture, 0, (void *)t); quad(g);
}
static void s_t_srgb(G *g) { SS(0, SRGBTEXTURE, 1); s_t_argb(g); }
static void s_t_address(G *g) { SS(0, ADDRESSU, D3DTADDRESS_MIRROR); SS(0, ADDRESSV, D3DTADDRESS_BORDER); SS(0, BORDERCOLOR, 0xffffffff); D3DMATRIX m; matrix(&m, 0, 3, 0, 0, 0); m._31 = m._32 = -.7f; D(SetTransform, D3DTS_TEXTURE0, &m); TS(0, TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2); s_t_argb(g); }
static void s_t_projected(G *g) { shaders(g, PASS "sampler s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2Dproj(s, float4(t, 0, 0.5 + t.y)); }", "vs_2_0", "ps_2_0"); s_t_linear(g); }
static void s_t_automip(G *g) { IDirect3DTexture9 *t = 0; IDirect3DSurface9 *s = 0; OK(D(CreateTexture, 64, 64, 0, D3DUSAGE_AUTOGENMIPMAP | D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &t, 0)); if (bad) return; IDirect3DTexture9_GetSurfaceLevel(t, 0, &s); D(SetRenderTarget, 0, s); D(SetDepthStencilSurface, 0); D(Clear, 0, 0, 1, 0xff00ff00, 1, 0); D3DRECT r = {0, 0, 32, 64}; D(Clear, 1, &r, 1, 0xffff0000, 1, 0); D(SetRenderTarget, 0, g->rt); D(SetDepthStencilSurface, g->ds);
    SS(0, MIPFILTER, 1); Tl v[4] = {{9.5f, 9.5f, 0, 1, ~0u, 0, 0}, {25.5f, 9.5f, 0, 1, ~0u, 1, 0}, {9.5f, 25.5f, 0, 1, ~0u, 0, 1}, {25.5f, 25.5f, 0, 1, ~0u, 1, 1}}; D(SetTexture, 0, (void *)t); D(SetFVF, TL); for (int i = 0; i < 3; i++) { OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v)); for (int k = 0; k < 4; k++) v[k].x += 40; v[1].x += 10, v[3].x += 10; } }

/* ---- targets, depth, blending ---- */
static void s_depth(G *g) { RS(ZENABLE, 1); s_ff_up(g); RS(ZFUNC, D3DCMP_GREATER); s_ff_up(g); }
static void s_bias(G *g) { RS(ZENABLE, 1); s_ff_up(g); RS(DEPTHBIAS, fb(-.01f)); RS(SLOPESCALEDEPTHBIAS, fb(-.5f)); seed = 5; s_ff_up(g); }
static void s_stencil(G *g) { RS(STENCILENABLE, 1); RS(STENCILPASS, D3DSTENCILOP_INCR); RS(CULLMODE, 1); s_ff_up(g); RS(TWOSIDEDSTENCILMODE, 1); RS(STENCILFUNC, D3DCMP_EQUAL); RS(STENCILREF, 1); RS(CCW_STENCILFUNC, D3DCMP_LESSEQUAL); RS(CCW_STENCILPASS, D3DSTENCILOP_ZERO); s_ff_up(g); }
static void s_cull(G *g) { RS(CULLMODE, D3DCULL_CW); s_ff_up(g); }
static void s_wire(G *g) { RS(FILLMODE, D3DFILL_WIREFRAME); s_ff_up(g); }
static void s_blend(G *g) { RS(ALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_SRCALPHA); RS(DESTBLEND, D3DBLEND_INVSRCALPHA); s_ff_up(g); RS(BLENDOP, D3DBLENDOP_REVSUBTRACT); RS(SRCBLEND, D3DBLEND_BLENDFACTOR); RS(DESTBLEND, D3DBLEND_ONE); RS(BLENDFACTOR, 0xff804020); s_ff_up(g); }
static void s_blend_sep(G *g) { RS(ALPHABLENDENABLE, 1); RS(SEPARATEALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_DESTALPHA); RS(DESTBLEND, D3DBLEND_INVDESTCOLOR); RS(SRCBLENDALPHA, D3DBLEND_ONE); RS(DESTBLENDALPHA, D3DBLEND_INVSRCALPHA); s_ff_up(g); }
static void s_mask(G *g) { RS(COLORWRITEENABLE, 5); s_ff_up(g); }
static void s_scissor(G *g) { RECT r = {30, 50, 200, 180}; D(SetScissorRect, &r); RS(SCISSORTESTENABLE, 1); s_ff_up(g); D(Clear, 0, 0, 1, 0xff123456, 1, 0); RS(SCISSORTESTENABLE, 0); D3DVIEWPORT9 v = {60, 70, 100, 90, .2f, .8f}; D(SetViewport, &v); s_ff_up(g); }
static void s_clear(G *g) { D3DRECT r[3] = {{10, 10, 60, 90}, {50, 50, 150, 100}, {200, 0, 256, 256}}; D3DVIEWPORT9 v = {20, 20, 220, 200, 0, 1}; D(SetViewport, &v); OK(D(Clear, 3, r, 1, 0xffabcdef, 1, 0)); RS(ZENABLE, 1); OK(D(Clear, 1, r, 2, 0, 0, 0)); s_ff_up(g); }
static void s_srgb_write(G *g) { RS(SRGBWRITEENABLE, 1); s_ff_up(g); }
static void s_target(G *g) { // a texture that was drawn to, of three formats
    static const D3DFORMAT f[3] = {D3DFMT_X8R8G8B8, D3DFMT_A16B16G16R16F, D3DFMT_R5G6B5};
    for (int i = 0; i < 3; i++) {
        IDirect3DTexture9 *t = 0; IDirect3DSurface9 *s = 0; D3DVIEWPORT9 v = {i % 2 * 128, i / 2 * 128, 128, 128, 0, 1}; OK(D(CreateTexture, 128, 128, 1, D3DUSAGE_RENDERTARGET, f[i], D3DPOOL_DEFAULT, &t, 0)); if (bad) return; IDirect3DTexture9_GetSurfaceLevel(t, 0, &s);
        D(SetTexture, 0, 0); OK(D(SetRenderTarget, 0, s)); D(Clear, 0, 0, 1, 0xff101010 * (i + 1), 1, 0); s_ff_up(g); D(SetRenderTarget, 0, g->rt); D(SetViewport, &v); textured(g, t, 1);
    }
}
static void s_mrt(G *g) { IDirect3DTexture9 *t[2] = {0}; IDirect3DSurface9 *s; for (int i = 0; i < 2; i++) { OK(D(CreateTexture, 256, 256, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t[i], 0)); if (bad) return; IDirect3DTexture9_GetSurfaceLevel(t[i], 0, &s); OK(D(SetRenderTarget, i, s)); } D(Clear, 0, 0, 1, 0xff333333, 1, 0);
    shaders(g, PASS "struct R { float4 a : COLOR0; float4 b : COLOR1; }; R ps(float4 c : COLOR0) { R r; r.a = c; r.b = 1 - c; return r; }", "vs_2_0", "ps_2_0"); s_ff_up(g); D(SetRenderTarget, 1, 0); D(SetRenderTarget, 0, g->rt); shaders(g, PASS "sampler a : register(s0); sampler b : register(s1); float4 ps(float2 t : TEXCOORD0) : COLOR { return t.x < 0.5 ? tex2D(a, t) : tex2D(b, t); }", "vs_2_0", "ps_2_0"); D(SetTexture, 1, (void *)t[1]); textured(g, t[0], 1); }
static void s_msaa(G *g) { IDirect3DSurface9 *s = 0; OK(D(CreateRenderTarget, 256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, 0, 0, &s, 0)); if (bad) return; D(SetDepthStencilSurface, 0); OK(D(SetRenderTarget, 0, s)); D(Clear, 0, 0, 1, 0xff202020, 1, 0); s_ff_up(g); OK(D(StretchRect, s, 0, g->rt, 0, 0)); D(SetRenderTarget, 0, g->rt); D(SetDepthStencilSurface, g->ds); }
static void s_stretch(G *g) { IDirect3DSurface9 *s = 0; s_ff_up(g); OK(D(CreateRenderTarget, 200, 200, D3DFMT_A8R8G8B8, 0, 0, 0, &s, 0)); if (bad) return; RECT a = {20, 30, 120, 130}, b = {0, 0, 200, 150}, c = {10, 10, 60, 60}, e = {190, 5, 240, 55}; OK(D(StretchRect, g->rt, &a, s, &b, D3DTEXF_POINT)); OK(D(StretchRect, s, &b, g->rt, &a, D3DTEXF_LINEAR)); OK(D(StretchRect, s, &c, g->rt, &e, 0)); OK(D(ColorFill, g->rt, &c, 0xff00ffff)); }
static void s_lock_target(G *g) { IDirect3DSurface9 *s = 0; D3DLOCKED_RECT r; OK(D(CreateRenderTarget, 256, 256, D3DFMT_X8R8G8B8, 0, 0, 1, &s, 0)); if (bad) return; D(SetRenderTarget, 0, s); D(Clear, 0, 0, 1, 0xff335577, 1, 0); s_ff_up(g); RECT a = {40, 50, 90, 80}; OK(IDirect3DSurface9_LockRect(s, &r, &a, 0)); if (bad) return; for (int y = 0; y < 30; y++) for (int x = 0; x < 50; x++) ((UINT *)((char *)r.pBits + y * r.Pitch))[x] ^= 0xffffff; IDirect3DSurface9_UnlockRect(s); OK(D(StretchRect, s, 0, g->rt, 0, 0)); D(SetRenderTarget, 0, g->rt); }
static void s_offscreen(G *g) { IDirect3DSurface9 *s = 0; D3DLOCKED_RECT r; OK(D(CreateOffscreenPlainSurface, 100, 80, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s, 0)); if (bad) return; OK(IDirect3DSurface9_LockRect(s, &r, 0, 0)); if (bad) return; for (int y = 0; y < 80; y++) memcpy((char *)r.pBits + y * r.Pitch, smooth + y * 256, 400); IDirect3DSurface9_UnlockRect(s); RECT a = {100, 20, 200, 100}, b = {0, 120, 256, 250}; OK(D(StretchRect, s, 0, g->rt, &a, 0)); OK(D(StretchRect, s, 0, g->rt, &b, D3DTEXF_LINEAR)); }
static void s_backbuffer(G *g) { IDirect3DSurface9 *b = 0; OK(D(GetBackBuffer, 0, 0, 0, &b)); if (bad) return; D(SetRenderTarget, 0, b); D(SetDepthStencilSurface, 0); for (int i = 0; i < 3; i++) { D(Clear, 0, 0, 1, 0xff205080, 1, 0); seed = i; s_ff_up(g); if (i < 2) { D(EndScene); OK(D(Present, 0, 0, 0, 0)); D(BeginScene); } } OK(D(StretchRect, b, 0, g->rt, 0, 0)); D(SetRenderTarget, 0, g->rt); D(SetDepthStencilSurface, g->ds); }
static void s_shadow(G *g) { IDirect3DTexture9 *z = 0; IDirect3DSurface9 *s = 0; OK(D(CreateTexture, 256, 256, 1, D3DUSAGE_DEPTHSTENCIL, MAKEFOURCC('I', 'N', 'T', 'Z'), D3DPOOL_DEFAULT, &z, 0)); if (bad) { bad = 0, skip = 1; return; } IDirect3DTexture9_GetSurfaceLevel(z, 0, &s); D(SetDepthStencilSurface, s); D(Clear, 0, 0, 2, 0, 1, 0); RS(ZENABLE, 1); s_ff_up(g); D(SetDepthStencilSurface, g->ds); RS(ZENABLE, 0); shaders(g, PASS "sampler s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2D(s, t).rrrr; }", "vs_2_0", "ps_2_0"); textured(g, z, 1); }
static void s_queries(G *g) { IDirect3DQuery9 *q[3] = {0}; DWORD n = 0; BOOL e = 0; UINT64 f = 0; OK(D(CreateQuery, D3DQUERYTYPE_OCCLUSION, &q[0])); OK(D(CreateQuery, D3DQUERYTYPE_EVENT, &q[1])); OK(D(CreateQuery, D3DQUERYTYPE_TIMESTAMPFREQ, &q[2])); if (bad) return; IDirect3DQuery9_Issue(q[0], D3DISSUE_BEGIN); RS(ZENABLE, 0); quad(g); IDirect3DQuery9_Issue(q[0], D3DISSUE_END); IDirect3DQuery9_Issue(q[1], D3DISSUE_END); IDirect3DQuery9_Issue(q[2], D3DISSUE_END); for (int i = 0; i < 3; i++) { HRESULT r; int k = 0; while ((r = IDirect3DQuery9_GetData(q[i], i == 0 ? (void *)&n : i == 1 ? (void *)&e : &f, i < 2 ? 4 : 8, D3DGETDATA_FLUSH)) == S_FALSE && k++ < 5000) Sleep(1); OK(r == S_FALSE ? E_FAIL : r); } DWORD c = n == 65536 && e && f ? 0xff00ff00 : 0xffff0000; if (c != 0xff00ff00) print("queries: %d, %d, %d", n, e, (int)f); D3DRECT r = {20, 20, 200, 200}; D(Clear, 1, &r, 1, c, 1, 0); }
static void s_many(G *g) { shaders(g, "float4 k : register(c0); struct O { float4 p : POSITION; float4 c : COLOR0; }; O vs(float4 p : POSITION, float4 c : COLOR0) { O o; o.p = p * float4(0.1, 0.1, 1, 1) + k; o.c = c; return o; } float4 ps(float4 c : COLOR0) : COLOR { return c; }", "vs_2_0", "ps_2_0"); IDirect3DVertexBuffer9 *v = 0; void *m; static Vtx a[900]; fill(a, 900); OK(D(CreateVertexBuffer, sizeof a, 0, FVF, D3DPOOL_MANAGED, &v, 0)); if (bad) return; IDirect3DVertexBuffer9_Lock(v, 0, 0, &m, 0); memcpy(m, a, sizeof a); IDirect3DVertexBuffer9_Unlock(v); D(SetFVF, FVF); D(SetStreamSource, 0, v, 0, sizeof *a); for (int i = 0; i < 20000; i++) { float k[4] = {(i % 141) / 70.f - 1, (i / 141) / 70.f - 1, 0, 0}; D(SetVertexShaderConstantF, 0, k, 1); D(DrawPrimitive, D3DPT_TRIANGLELIST, (i % 300) * 3, 1); } }

/* ---- texture stage operations ---- */
static void s_ops_mod2x(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_MODULATE2X); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_MODULATE2X); TS(1, ALPHAARG1, D3DTA_TEXTURE); TS(1, ALPHAARG2, D3DTA_CURRENT);
    quad(g);
}
static void s_ops_addsigned2x(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_ADDSIGNED2X); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_ADDSIGNED2X); TS(1, ALPHAARG1, D3DTA_TEXTURE); TS(1, ALPHAARG2, D3DTA_CURRENT);
    quad(g);
}
static void s_ops_subtract(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_SUBTRACT); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_SUBTRACT); TS(1, ALPHAARG1, D3DTA_TEXTURE); TS(1, ALPHAARG2, D3DTA_CURRENT);
    quad(g);
}
static void s_ops_dot3(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_DOTPRODUCT3); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    quad(g);
}
static void s_ops_blend(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    static const DWORD op[3] = {D3DTOP_BLENDDIFFUSEALPHA, D3DTOP_BLENDTEXTUREALPHA, D3DTOP_BLENDCURRENTALPHA};
    D3DVIEWPORT9 vp[3] = {{0, 0, 128, 128, 0, 1}, {128, 0, 128, 128, 0, 1}, {0, 128, 128, 128, 0, 1}};
    Vtx v[4] = {{-1, 1, .5f, 0x20ffffff, 0, 0}, {1, 1, .5f, 0xe0ffffff, 1, 0}, {-1, -1, .5f, 0x80ffffff, 0, 1}, {1, -1, .5f, 0x40ffffff, 1, 1}};
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    OK(D(SetFVF, FVF));
    for (int i = 0; i < 3; i++) { D(SetViewport, &vp[i]); TS(1, COLOROP, op[i]); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v)); }
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}
static void s_ops_lerp(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    Vtx v[4] = {{-1, 1, .5f, 0x20ff8040, 0, 0}, {1, 1, .5f, 0xe04080ff, 1, 0}, {-1, -1, .5f, 0x80ffffff, 0, 1}, {1, -1, .5f, 0x4080ff40, 1, 1}};
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_LERP); TS(1, COLORARG0, D3DTA_DIFFUSE); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}
static void s_ops_modalpha(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_MODULATEALPHA_ADDCOLOR); TS(1, COLORARG1, D3DTA_CURRENT); TS(1, COLORARG2, D3DTA_TEXTURE); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    quad(g);
}
static void s_ops_temp(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, COLOROP, D3DTOP_SELECTARG1); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE); TS(0, RESULTARG, D3DTA_TEMP);
    TS(1, COLOROP, D3DTOP_ADD); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_TEMP); TS(1, ALPHAOP, D3DTOP_ADD); TS(1, ALPHAARG1, D3DTA_TEXTURE); TS(1, ALPHAARG2, D3DTA_TEMP); TS(1, RESULTARG, D3DTA_CURRENT);
    quad(g);
}
static void s_ops_constant(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth), *b = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, noise);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)b); for (int i = 0; i < 2; i++) { SS(i, MINFILTER, 1); SS(i, MAGFILTER, 1); }
    TS(0, CONSTANT, 0x80ff8040); TS(1, CONSTANT, 0x40c080ff);
    TS(0, COLOROP, D3DTOP_MODULATE); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, COLORARG2, D3DTA_CONSTANT); TS(0, ALPHAOP, D3DTOP_MODULATE); TS(0, ALPHAARG1, D3DTA_TEXTURE); TS(0, ALPHAARG2, D3DTA_CONSTANT);
    TS(1, COLOROP, D3DTOP_MULTIPLYADD); TS(1, COLORARG0, D3DTA_CURRENT); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CONSTANT); TS(1, ALPHAOP, D3DTOP_MODULATE); TS(1, ALPHAARG1, D3DTA_TEXTURE); TS(1, ALPHAARG2, D3DTA_CONSTANT);
    quad(g);
}
static void s_ops_bump(G *g) {
    static BYTE b[128 * 1024];
    for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) { b[y * 1024 + x * 2] = (BYTE)(signed char)(((x * 3 + y) % 13 - 6) * 2); b[y * 1024 + x * 2 + 1] = (BYTE)(signed char)(((x + y * 5) % 11 - 5) * 2); }
    IDirect3DTexture9 *a = tex(g, D3DFMT_V8U8, 128, 128, 1, 2, D3DPOOL_MANAGED, (UINT *)b), *c = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth);
    if (bad) return;
    D(SetTexture, 0, (void *)a); D(SetTexture, 1, (void *)c); SS(0, MINFILTER, 1); SS(0, MAGFILTER, 1); SS(1, MINFILTER, 2); SS(1, MAGFILTER, 2);
    TS(0, BUMPENVMAT00, fb(.1f)); TS(0, BUMPENVMAT01, fb(0)); TS(0, BUMPENVMAT10, fb(0)); TS(0, BUMPENVMAT11, fb(.1f));
    TS(0, COLOROP, D3DTOP_BUMPENVMAP); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, COLORARG2, D3DTA_CURRENT); TS(0, ALPHAOP, D3DTOP_SELECTARG1); TS(0, ALPHAARG1, D3DTA_TEXTURE);
    TS(1, COLOROP, D3DTOP_MODULATE); TS(1, COLORARG1, D3DTA_TEXTURE); TS(1, COLORARG2, D3DTA_CURRENT); TS(1, ALPHAOP, D3DTOP_SELECTARG1); TS(1, ALPHAARG1, D3DTA_TEXTURE);
    quad(g);
}

/* ---- more blending and stencil ---- */
static void s_blend_minmax(G *g) {
    RS(ALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_ONE); RS(DESTBLEND, D3DBLEND_ONE); RS(BLENDOP, D3DBLENDOP_MIN); s_ff_up(g);
    RS(BLENDOP, D3DBLENDOP_MAX); s_ff_up(g);
}
static void s_blend_destcolor(G *g) { RS(ALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_DESTCOLOR); RS(DESTBLEND, D3DBLEND_ZERO); RS(BLENDOP, D3DBLENDOP_ADD); s_ff_up(g); }
static void s_blend_factor(G *g) { RS(ALPHABLENDENABLE, 1); RS(BLENDFACTOR, 0xff804020); RS(SRCBLEND, D3DBLEND_BLENDFACTOR); RS(DESTBLEND, D3DBLEND_INVBLENDFACTOR); s_ff_up(g); }
static void s_blend_premul(G *g) { RS(ALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_ONE); RS(DESTBLEND, D3DBLEND_INVSRCALPHA); s_ff_up(g); }
static void s_stencil_ops(G *g) {
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}, left = {0, 0, 160, 256, 0, 1};
    RS(STENCILENABLE, 1); RS(STENCILFUNC, D3DCMP_ALWAYS); RS(COLORWRITEENABLE, 0);
    RS(STENCILPASS, D3DSTENCILOP_INVERT); quad(g);
    D(SetViewport, &left); RS(STENCILPASS, D3DSTENCILOP_REPLACE); RS(STENCILREF, 0x55); quad(g);
    D(SetViewport, &full); RS(STENCILPASS, D3DSTENCILOP_DECRSAT); quad(g);
    RS(COLORWRITEENABLE, 0xf); RS(STENCILFUNC, D3DCMP_EQUAL); RS(STENCILREF, 0x54); RS(STENCILPASS, D3DSTENCILOP_KEEP); quad(g);
}
static void s_stencil_mask(G *g) {
    RS(STENCILENABLE, 1); RS(COLORWRITEENABLE, 0); RS(STENCILFUNC, D3DCMP_ALWAYS); RS(STENCILPASS, D3DSTENCILOP_REPLACE);
    RS(STENCILWRITEMASK, 0x0f); RS(STENCILREF, 0x5a); quad(g);
    RS(COLORWRITEENABLE, 0xf); RS(STENCILWRITEMASK, 0xff); RS(STENCILPASS, D3DSTENCILOP_KEEP);
    RS(STENCILMASK, 0x0f); RS(STENCILFUNC, D3DCMP_EQUAL); RS(STENCILREF, 0x3a); quad(g);
}
static void s_depth_always(G *g) {
    RS(ZENABLE, 1); RS(ZWRITEENABLE, 0); RS(ZFUNC, D3DCMP_ALWAYS); s_ff_up(g);
    RS(ZWRITEENABLE, 1); RS(ZFUNC, D3DCMP_LESS); seed = 321; s_ff_up(g);
}
static void s_fog_exp(G *g) { camera(g); RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff4080c0); RS(FOGTABLEMODE, D3DFOG_EXP); RS(FOGDENSITY, fb(.3f)); ball(g); }
static void s_fog_range(G *g) {
    camera(g); RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff4080c0); RS(FOGTABLEMODE, D3DFOG_NONE); RS(FOGVERTEXMODE, D3DFOG_LINEAR);
    RS(FOGSTART, fb(3)); RS(FOGEND, fb(5.5f)); RS(RANGEFOGENABLE, 1); ball(g);
}
static void s_fog_tl(G *g) {
    Tl v[4] = {{20.5f, 20.5f, .1f, 1, 0xffff2020, 0, 0}, {236.5f, 20.5f, .1f, 1, 0xff20ff20, 1, 0}, {20.5f, 236.5f, .95f, 1, 0xff2020ff, 0, 1}, {236.5f, 236.5f, .95f, 1, 0xffffffff, 1, 1}};
    RS(FOGENABLE, 1); RS(FOGCOLOR, 0xff804020); RS(FOGTABLEMODE, D3DFOG_LINEAR); RS(FOGSTART, fb(.2f)); RS(FOGEND, fb(.9f));
    OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}

/* ---- lights and texgen ---- */
static void s_lights_three(G *g) {
    D3DLIGHT9 a = {D3DLIGHT_DIRECTIONAL, {.5f, .4f, .3f, 1}, {1, 1, 1, 1}, {.1f, .1f, .1f, 1}};
    D3DLIGHT9 b = {D3DLIGHT_POINT, {.4f, .5f, .3f, 1}, {1, 1, 1, 1}, {0}};
    D3DLIGHT9 c = {D3DLIGHT_SPOT, {.3f, .3f, .5f, 1}, {1, 1, 1, 1}, {0}};
    a.Direction = (D3DVECTOR){.6f, -.4f, .7f};
    b.Position = (D3DVECTOR){1.5f, 1.5f, 1}; b.Range = 20, b.Attenuation0 = .3f, b.Attenuation1 = .2f;
    c.Position = (D3DVECTOR){0, 0, 0}; c.Direction = (D3DVECTOR){.05f, .02f, 1}; c.Range = 20, c.Attenuation0 = 1, c.Falloff = 1, c.Theta = .2f, c.Phi = .4f;
    camera(g); material(g);
    D(SetLight, 0, &a); D(SetLight, 1, &b); D(SetLight, 2, &c);
    D(LightEnable, 0, 1); D(LightEnable, 1, 1); D(LightEnable, 2, 1); ball(g);
}
static void s_light_local(G *g) {
    D3DLIGHT9 l = {D3DLIGHT_DIRECTIONAL, {.7f, .7f, .7f, 1}, {1, 1, 1, 1}, {.1f, .1f, .1f, 1}};
    l.Direction = (D3DVECTOR){.5f, -.4f, .75f};
    camera(g); material(g); RS(LOCALVIEWER, 0);
    D(SetLight, 0, &l); D(LightEnable, 0, 1); ball(g);
}
static void s_material_sources(G *g) {
    D3DLIGHT9 l = {D3DLIGHT_DIRECTIONAL, {1, 1, 1, 1}, {1, 1, 1, 1}, {0}};
    l.Direction = (D3DVECTOR){.6f, -.4f, .7f};
    camera(g); material(g); RS(DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1); RS(EMISSIVEMATERIALSOURCE, D3DMCS_COLOR1);
    D(SetLight, 0, &l); D(LightEnable, 0, 1); ball(g);
}
static void s_texgen_pos(G *g) {
    IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth); if (bad) return;
    camera(g); TS(0, TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEPOSITION);
    D3DMATRIX m = {0}; m._11 = m._22 = .4f, m._41 = m._42 = .5f, m._33 = m._44 = 1;
    D(SetTransform, D3DTS_TEXTURE0, &m); TS(0, TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
    D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 2); SS(0, MAGFILTER, 2); ball(g);
}
static void s_texgen_reflect(G *g) {
    IDirect3DCubeTexture9 *t = 0; D3DLOCKED_RECT r;
    OK(D(CreateCubeTexture, 32, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &t, 0)); if (bad) return;
    for (int f = 0; f < 6; f++) { OK(IDirect3DCubeTexture9_LockRect(t, f, 0, &r, 0, 0)); if (bad) return; for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) ((UINT *)((char *)r.pBits + y * r.Pitch))[x] = 0xff000000 | (f * 40 + 20) << 16 | x * 8 << 8 | y * 8; OK(IDirect3DCubeTexture9_UnlockRect(t, f, 0)); }
    camera(g); TS(0, TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR);
    D3DMATRIX m = {0}; m._11 = m._22 = m._33 = m._44 = 1;
    D(SetTransform, D3DTS_TEXTURE0, &m); TS(0, TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT3);
    D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 1); SS(0, MAGFILTER, 1); ball(g); // point: Metal filters across the faces' edges, Direct3D 9 does not say
}

/* ---- pixel shaders ---- */
static void s_ps_kill(G *g) {
    shaders(g, PASS "float4 ps(float2 t : TEXCOORD0) : COLOR { clip(frac(t.x * 4) - 0.25); return float4(t.x, t.y, frac(t.x * 4), 1); }", "vs_2_0", "ps_2_0");
    if (bad) return;
    quad(g);
}
static void s_ps_depth(G *g) {
    shaders(g, "struct O { float4 p : POSITION; float4 c : COLOR0; }; struct P { float4 c : COLOR0; float d : DEPTH; };\nfloat z : register(c0); float4 k : register(c1);\nO vs(float4 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) { O o; o.p = p; o.c = c; return o; }\nP ps(float4 c : COLOR0) { P o; o.c = c * k; o.d = z; return o; }", "vs_2_0", "ps_3_0");
    if (bad) return;
    float z[4] = {.8f, 0, 0, 0}, k[4] = {1, 0, 0, 1};
    RS(ZENABLE, 1); RS(ZFUNC, D3DCMP_LESS);
    D(SetPixelShaderConstantF, 0, z, 1); D(SetPixelShaderConstantF, 1, k, 1); quad(g);
    D3DVIEWPORT9 v = {0, 0, 160, 256, 0, 1}; D(SetViewport, &v);
    z[0] = .3f; k[0] = 0; k[1] = 1; D(SetPixelShaderConstantF, 0, z, 1); D(SetPixelShaderConstantF, 1, k, 1); quad(g);
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}
static void s_ps_loops(G *g) {
    shaders(g, PASS "int n : register(i0);\nfloat4 ps(float2 t : TEXCOORD0) : COLOR { float4 c = 0; [loop] for (int i = 0; i < n; i++) c += float4(t.x, t.y, 0.5, 0) * (i + 1) * 0.05; return float4(c.r, c.g, c.b, 1); }", "vs_3_0", "ps_3_0");
    if (bad) return;
    int n[4] = {5, 0, 0, 0}; D(SetPixelShaderConstantI, 0, n, 1); quad(g);
}
static void s_ps_texgrad(G *g) {
    IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 8, 4, D3DPOOL_MANAGED, noise); if (bad) return;
    shaders(g, PASS "sampler s : register(s0); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2Dgrad(s, t, float2(0.01 + t.x * 0.06, 0), float2(0, 0.01 + t.y * 0.06)); }", "vs_3_0", "ps_3_0");
    if (bad) return;
    D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 1); SS(0, MAGFILTER, 1); SS(0, MIPFILTER, 1); quad(g);
}
static void s_ps_branches(G *g) {
    shaders(g, PASS "bool flag : register(b0);\nfloat4 ps(float2 t : TEXCOORD0) : COLOR { if (flag) return float4(t.x, 0.2 + t.y * 0.5, 0.8, 1); return float4(0.8, t.y, 0.2 + t.x * 0.5, 1); }", "vs_3_0", "ps_3_0");
    if (bad) return;
    D3DVIEWPORT9 l = {0, 0, 128, 256, 0, 1}, r = {128, 0, 128, 256, 0, 1};
    BOOL b = 1;
    D(SetPixelShaderConstantB, 0, &b, 1); D(SetViewport, &l); quad(g);
    b = 0; D(SetPixelShaderConstantB, 0, &b, 1); D(SetViewport, &r); quad(g);
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}

/* ---- vertex shaders and buffers ---- */
static void s_vs_relative(G *g) {
    shaders(g, "float4 a[40] : register(c0);\nstruct O { float4 p : POSITION; float4 c : COLOR0; };\nO vs(float4 p : POSITION, float4 c : COLOR0, float2 t : TEXCOORD0) { O o; int i = (int)(t.x * 20.0); o.p = p; o.c = a[i]; return o; }\nfloat4 ps(float4 c : COLOR0) : COLOR { return c; }", "vs_2_0", "ps_2_0");
    if (bad) return;
    float a[160]; for (int j = 0; j < 40; j++) { a[j * 4] = (j % 5) / 4.f; a[j * 4 + 1] = (j / 5) / 8.f; a[j * 4 + 2] = ((j * 7) % 11) / 10.f; a[j * 4 + 3] = 1; }
    D(SetVertexShaderConstantF, 0, a, 40);
    Vtx v[90]; fill(v, 90); OK(D(SetFVF, FVF)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 30, v, sizeof *v));
}
static void s_vs_many_outputs(G *g) {
    shaders(g, "struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; };\n"
        "struct O { float4 p : POSITION; float4 c : COLOR0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 d : TEXCOORD2; float4 e : TEXCOORD3; float4 f : TEXCOORD4; float4 g : TEXCOORD5; float4 h : TEXCOORD6; float4 j : TEXCOORD7; float4 k : TEXCOORD8; };\n"
        "O vs(V i) { O o; o.p = i.p; o.c = i.c; o.a = float4(i.t.x, i.t.y, 1 - i.t.x, 1 - i.t.y); o.b = float4(i.t.x * 0.5 + 0.1, i.t.y * 0.5 + 0.1, i.t.x, 0.5); o.d = float4(i.t.y, i.t.x * 0.25, 0.75, i.t.y * 0.5); o.e = float4(1 - i.t.y, 0.25, i.t.x, 0.5 + i.t.x * 0.25); o.f = float4(i.t.x * 0.75, 0.1 + i.t.y * 0.5, 0.5, i.t.x); o.g = float4(0.9 - i.t.x * 0.5, i.t.y, i.t.x * 0.5, 0.5); o.h = float4(i.t.y * 0.5, 0.2, 1 - i.t.x * 0.5, i.t.x); o.j = float4(i.t.x, 0.3, i.t.y, 0.5); o.k = float4(0.5, i.t.x * 0.5 + i.t.y * 0.5, 0.8, 1 - i.t.x * 0.25); return o; }\n"
        "float4 ps(float4 c : COLOR0, float4 a : TEXCOORD0, float4 b : TEXCOORD1, float4 d : TEXCOORD2, float4 e : TEXCOORD3, float4 f : TEXCOORD4, float4 g : TEXCOORD5, float4 h : TEXCOORD6, float4 j : TEXCOORD7, float4 k : TEXCOORD8) : COLOR { float4 r = (c + a + b + d + e + f + g + h + j + k) * 0.1; return float4(r.r, r.g, r.b, 1); }",
        "vs_3_0", "ps_3_0");
    if (bad) return;
    quad(g);
}
static void s_state_block(G *g) {
    IDirect3DStateBlock9 *sb = 0;
    OK(D(BeginStateBlock));
    RS(ALPHABLENDENABLE, 1); RS(SRCBLEND, D3DBLEND_SRCALPHA); RS(DESTBLEND, D3DBLEND_INVSRCALPHA);
    TS(0, COLOROP, D3DTOP_MODULATE); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, COLORARG2, D3DTA_DIFFUSE);
    OK(D(EndStateBlock, &sb)); if (bad) return;
    RS(ALPHABLENDENABLE, 0); RS(SRCBLEND, D3DBLEND_ONE); RS(DESTBLEND, D3DBLEND_ZERO);
    TS(0, COLOROP, D3DTOP_SELECTARG2); TS(0, COLORARG1, D3DTA_TEXTURE); TS(0, COLORARG2, D3DTA_DIFFUSE);
    OK(IDirect3DStateBlock9_Apply(sb));
    IDirect3DTexture9 *t = tex(g, D3DFMT_A8R8G8B8, 128, 128, 1, 4, D3DPOOL_MANAGED, smooth); if (bad) return;
    textured(g, t, 1);
}
static void s_viewport_small(G *g) {
    D3DVIEWPORT9 v[4] = {{0, 0, 128, 128, 0, 1}, {128, 0, 128, 128, .2f, .8f}, {0, 128, 128, 128, .5f, 1}, {128, 128, 128, 128, 0, .5f}};
    OK(D(Clear, 0, 0, 2, 0, .65f, 0));
    RS(ZENABLE, 1); RS(ZFUNC, D3DCMP_LESS);
    for (int i = 0; i < 4; i++) { D(SetViewport, &v[i]); s_ff_up(g); }
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}
static void s_index32(G *g) {
    IDirect3DVertexBuffer9 *v = 0; IDirect3DIndexBuffer9 *x = 0; void *m;
    OK(D(CreateVertexBuffer, 70000 * sizeof(Vtx), 0, FVF, D3DPOOL_MANAGED, &v, 0));
    OK(D(CreateIndexBuffer, 180 * 4, 0, D3DFMT_INDEX32, D3DPOOL_MANAGED, &x, 0)); if (bad) return;
    OK(IDirect3DVertexBuffer9_Lock(v, 0, 0, &m, 0)); if (bad) return;
    Vtx *p = (Vtx *)m;
    for (int i = 0; i < 70000; i++) p[i] = (Vtx){(rnd() % 2400) / 1000.f - 1.2f, (rnd() % 2400) / 1000.f - 1.2f, (rnd() % 1000) / 1000.f, rnd() | rnd() << 24, (rnd() % 100) / 50.f, (rnd() % 100) / 50.f};
    IDirect3DVertexBuffer9_Unlock(v);
    OK(IDirect3DIndexBuffer9_Lock(x, 0, 0, &m, 0)); if (bad) return;
    DWORD *q = (DWORD *)m; for (int i = 0; i < 180; i++) q[i] = 65536 + (i * 173 + 17) % 4464;
    IDirect3DIndexBuffer9_Unlock(x);
    OK(D(SetFVF, FVF)); OK(D(SetStreamSource, 0, v, 0, sizeof(Vtx))); OK(D(SetIndices, x));
    OK(D(DrawIndexedPrimitive, D3DPT_TRIANGLELIST, 0, 0, 70000, 0, 60));
}

/* ---- more strips and textures ---- */
static void s_strips(G *g) {
    Vtx v[8] = {
        {-.95f, .95f, .5f, 0xffff0000, 0, 0}, {-.95f, -.95f, .5f, 0xffffff00, 0, 1}, {-.05f, .95f, .5f, 0xff00ff00, 1, 0}, {-.05f, -.95f, .5f, 0xff0000ff, 1, 1},
        {.05f, .95f, .5f, 0xffff00ff, 0, 0}, {.05f, -.95f, .5f, 0xff00ffff, 0, 1}, {.95f, .95f, .5f, 0xffffffff, 1, 0}, {.95f, -.95f, .5f, 0xff808080, 1, 1}};
    static const WORD x[10] = {0, 1, 2, 3, 3, 4, 4, 5, 6, 7};
    OK(D(SetFVF, FVF)); OK(D(DrawIndexedPrimitiveUP, D3DPT_TRIANGLESTRIP, 0, 8, 8, x, D3DFMT_INDEX16, v, sizeof *v));
}
static void s_tex_npot(G *g) {
    IDirect3DTexture9 *t = tex(g, D3DFMT_A8R8G8B8, 100, 60, 1, 4, D3DPOOL_MANAGED, noise); if (bad) return;
    Tl v[4] = {{20.5f, 20.5f, 0, 1, ~0u, 0, 0}, {220.5f, 20.5f, 0, 1, ~0u, 2, 0}, {20.5f, 140.5f, 0, 1, ~0u, 0, 2}, {220.5f, 140.5f, 0, 1, ~0u, 2, 2}};
    SS(0, ADDRESSU, D3DTADDRESS_WRAP); SS(0, ADDRESSV, D3DTADDRESS_WRAP); SS(0, MINFILTER, 1); SS(0, MAGFILTER, 1);
    D(SetTexture, 0, (void *)t); OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}
static void s_tex_lod_bias(G *g) {
    IDirect3DTexture9 *t = tex(g, D3DFMT_X8R8G8B8, 128, 128, 8, 4, D3DPOOL_MANAGED, noise); if (bad) return;
    Tl v[4] = {{29.5f, 39.5f, 0, 1, ~0u, 0, 0}, {157.5f, 39.5f, 0, 1, ~0u, 1.5f, 0}, {29.5f, 167.5f, 0, 1, ~0u, 0, 1.5f}, {157.5f, 167.5f, 0, 1, ~0u, 1.5f, 1.5f}};
    D(SetTexture, 0, (void *)t); SS(0, MINFILTER, 1); SS(0, MAGFILTER, 1); SS(0, MIPFILTER, 1); SS(0, MIPMAPLODBIAS, fb(1.5f));
    OK(D(SetFVF, TL)); OK(D(DrawPrimitiveUP, D3DPT_TRIANGLESTRIP, 2, v, sizeof *v));
}
static void s_surface_update(G *g) {
    IDirect3DTexture9 *a = tex(g, D3DFMT_R5G6B5, 64, 64, 1, 2, D3DPOOL_SYSTEMMEM, noise), *b = tex(g, D3DFMT_R5G6B5, 64, 64, 1, 2, D3DPOOL_SYSTEMMEM, smooth),
        *c = tex(g, D3DFMT_DXT1, 64, 64, 1, 8, D3DPOOL_SYSTEMMEM, noise), *e = tex(g, D3DFMT_DXT1, 64, 64, 1, 8, D3DPOOL_SYSTEMMEM, smooth);
    IDirect3DTexture9 *t0 = 0, *t1 = 0;
    IDirect3DSurface9 *sa = 0, *sb = 0, *sc = 0, *se = 0, *d0 = 0, *d1 = 0;
    if (bad) return;
    OK(D(CreateTexture, 64, 64, 1, 0, D3DFMT_R5G6B5, D3DPOOL_DEFAULT, &t0, 0));
    OK(D(CreateTexture, 64, 64, 1, 0, D3DFMT_DXT1, D3DPOOL_DEFAULT, &t1, 0)); if (bad) return;
    OK(IDirect3DTexture9_GetSurfaceLevel(a, 0, &sa)); OK(IDirect3DTexture9_GetSurfaceLevel(b, 0, &sb));
    OK(IDirect3DTexture9_GetSurfaceLevel(c, 0, &sc)); OK(IDirect3DTexture9_GetSurfaceLevel(e, 0, &se));
    OK(IDirect3DTexture9_GetSurfaceLevel(t0, 0, &d0)); OK(IDirect3DTexture9_GetSurfaceLevel(t1, 0, &d1)); if (bad) return;
    OK(D(UpdateTexture, (void *)a, (void *)t0)); OK(D(UpdateTexture, (void *)c, (void *)t1));
    RECT r = {8, 12, 32, 36}; POINT p = {16, 8};
    OK(D(UpdateSurface, sb, &r, d0, &p)); OK(D(UpdateSurface, se, &r, d1, &p));
    D3DVIEWPORT9 l = {0, 0, 128, 128, 0, 1}, rr = {128, 0, 128, 128, 0, 1};
    D(SetViewport, &l); textured(g, t0, 1);
    D(SetViewport, &rr); textured(g, t1, 1);
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}
static void s_rt_readback(G *g) {
    IDirect3DSurface9 *rt = 0, *sys = 0, *dst = 0; IDirect3DTexture9 *t = 0;
    OK(D(CreateRenderTarget, 100, 50, D3DFMT_A8R8G8B8, 0, 0, 0, &rt, 0));
    OK(D(CreateOffscreenPlainSurface, 100, 50, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, 0));
    OK(D(CreateTexture, 100, 50, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, 0)); if (bad) return;
    OK(IDirect3DTexture9_GetSurfaceLevel(t, 0, &dst)); if (bad) return;
    D(SetDepthStencilSurface, 0); OK(D(SetRenderTarget, 0, rt));
    D3DVIEWPORT9 v = {0, 0, 100, 50, 0, 1}; D(SetViewport, &v);
    D(Clear, 0, 0, 1, 0xff204080, 1, 0);
    s_ff_up(g);
    D(SetRenderTarget, 0, g->rt); D(SetDepthStencilSurface, g->ds);
    OK(D(GetRenderTargetData, rt, sys));
    OK(D(UpdateSurface, sys, 0, dst, 0));
    D3DVIEWPORT9 q = {28, 78, 200, 100, 0, 1}; D(SetViewport, &q);
    textured(g, t, 1);
    D3DVIEWPORT9 full = {0, 0, W, H, 0, 1}; D(SetViewport, &full);
}

static const struct { const char *name; void (*f)(G *); int tolerance; } all[] = {
#define S(n, t) {#n, s_##n, t}
    S(ff_up, 2), S(tl, 2), S(tl_texture, 1), S(tl_tci, 4), S(tl_rhw0, 2), S(light_dir, 4), S(light_point, 4), S(light_spot, 5), S(light_vertex, 4), S(ff_fog, 4), S(ff_fogv, 4), S(texgen, 3), S(stages, 3), S(alphatest, 2), S(flat, 1), S(fan, 2), S(fan_indexed, 2), S(points, 1), S(sprites, 1), S(lines, 3), S(clipplane, 2),
    S(vs20, 3), S(vs11, 2), S(sm3, 2), S(gradient, 4), S(vs_fog, 3), S(psonly, 3), S(vtexture, 2), S(buffers, 2), S(dynamic, 2), S(streams, 3), S(instances, 1),
    S(t_argb, 1), S(t_xrgb, 1), S(t_565, 1), S(t_1555, 1), S(t_x1555, 1), S(t_4444, 1), S(t_a8, 1), S(t_l8, 1), S(t_a8l8, 1), S(t_l16, 1), S(t_dxt1, 3), S(t_dxt3, 3), S(t_dxt5, 3), S(t_abgr, 1), S(t_1010102, 1), S(t_g16r16, 1), S(t_rgba16, 1), S(t_v8u8, 1), S(t_linear, 3), S(t_mips, 1), S(t_maxmip, 1), S(t_dynamic, 1), S(t_update, 1), S(t_cube, 1), S(t_volume, 3), S(t_srgb, 2), S(t_address, 1), S(t_projected, 8), S(t_automip, 2),
    S(depth, 2), S(bias, 2), S(stencil, 2), S(cull, 2), S(wire, 3), S(blend, 3), S(blend_sep, 3), S(mask, 2), S(scissor, 2), S(clear, 2), S(srgb_write, 3), S(target, 4), S(mrt, 2), S(msaa, 20), S(stretch, 3), S(lock_target, 2), S(offscreen, 4), S(backbuffer, 2), S(shadow, 2), S(queries, 0),
    S(ops_mod2x, 1), S(ops_addsigned2x, 1), S(ops_subtract, 1), S(ops_dot3, 1), S(ops_blend, 2),
    S(ops_lerp, 2), S(ops_modalpha, 1), S(ops_temp, 1), S(ops_constant, 1), S(ops_bump, 4),
    S(blend_minmax, 3), S(blend_destcolor, 3), S(blend_factor, 3), S(blend_premul, 3), S(stencil_ops, 1),
    S(stencil_mask, 1), S(depth_always, 2), S(fog_exp, 4), S(fog_range, 4), S(fog_tl, 4),
    S(lights_three, 4), S(light_local, 4), S(material_sources, 4), S(texgen_pos, 3), S(texgen_reflect, 3),
    S(ps_kill, 2), S(ps_depth, 1), S(ps_loops, 2), S(ps_texgrad, 4), S(ps_branches, 2),
    S(vs_relative, 2), S(vs_many_outputs, 2), S(state_block, 2), S(viewport_small, 2), S(index32, 2),
    S(strips, 2), S(tex_npot, 1), S(tex_lod_bias, 1), S(surface_update, 3), S(rt_readback, 2),
    S(many, 2),
};
enum { count = sizeof all / sizeof *all };
static UINT pic[2][W * H], cost[2];
static IDirect3DStateBlock9 *fresh[2];
static int make(G *g, int hw) {
    HMODULE m = LoadLibraryA("d3d9.dll");
    IDirect3D9 *d = 0; D3DADAPTER_IDENTIFIER9 id; D3DCAPS9 c;
    HWND w = CreateWindowExA(0, "STATIC", "d3d9", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50 + hw * 300, 50, 280, 300, 0, 0, 0, 0);
    scene = "driver", g->hw = hw;
    d = ((IDirect3D9 *(WINAPI *)(UINT))(void *)GetProcAddress(m, "Direct3DCreate9"))(D3D_SDK_VERSION);
    if (!d) { print("%s: no Direct3D 9", scene); return 0; }
    OK(IDirect3D9_GetAdapterIdentifier(d, 0, 0, &id)); OK(IDirect3D9_GetDeviceCaps(d, 0, D3DDEVTYPE_HAL, &c));
    print("%s: %s, %s, shaders %x %x, caps %x, %d bits", scene, id.Driver, id.Description, c.VertexShaderVersion, c.PixelShaderVersion, c.DevCaps, (int)sizeof(void *) * 8);
    for (int i = 0; i < sizeof c / 4; i += 8) { const UINT *q = (void *)&c; print("word %d: %x %x %x %x %x %x %x %x", i, q[i], q[i + 1], q[i + 2], q[i + 3], q[i + 4], q[i + 5], q[i + 6], q[i + 7]); }
    D3DPRESENT_PARAMETERS p = {W, H, D3DFMT_X8R8G8B8, 2, 0, 0, D3DSWAPEFFECT_COPY, w, 1};
    p.BackBufferCount = 1, p.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    OK(IDirect3D9_CreateDevice(d, 0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &p, &g->d)); if (bad) return 0;
    OK(D(CreateRenderTarget, W, H, D3DFMT_A8R8G8B8, 0, 0, 0, &g->rt, 0)); OK(D(CreateDepthStencilSurface, W, H, D3DFMT_D24S8, 0, 0, 0, &g->ds, 0)); OK(D(CreateOffscreenPlainSurface, W, H, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g->sys, 0));
    OK(D(CreateStateBlock, D3DSBT_ALL, &fresh[hw]));
    return !bad;
}
static void draw(G *g, int i) {
    D3DLOCKED_RECT r; LARGE_INTEGER a, b, f; D3DVIEWPORT9 v = {0, 0, W, H, 0, 1}; IDirect3DStateBlock9 *s = fresh[g->hw];
    scene = all[i].name, bad = 0, memset(pic[g->hw], 0, sizeof pic[0]);
    QueryPerformanceFrequency(&f);
    for (int k = 0; k < (i == count - 1 ? 2 : 1); k++) { // the speed test twice
        IDirect3DStateBlock9_Apply(s); OK(D(SetRenderTarget, 0, g->rt)); D(SetDepthStencilSurface, g->ds); D(SetViewport, &v);
        OK(D(Clear, 0, 0, 7, 0xff1a334d, 1, 0)); RS(CULLMODE, 1); RS(LIGHTING, 0); RS(ZENABLE, 0);
        seed = 1234 + i; QueryPerformanceCounter(&a); OK(D(BeginScene)); if (!bad) all[i].f(g); OK(D(EndScene));
        HRESULT e = D(GetRenderTargetData, g->rt, g->sys); if (!bad) OK(e);
        OK(IDirect3DSurface9_LockRect(g->sys, &r, 0, D3DLOCK_READONLY)); QueryPerformanceCounter(&b);
        if (bad) return;
        for (int y = 0; y < H; y++) memcpy(&pic[g->hw][y * W], (char *)r.pBits + y * r.Pitch, W * 4);
        IDirect3DSurface9_UnlockRect(g->sys);
    }
    cost[g->hw] = (int)((double)(b.QuadPart - a.QuadPart) * 1e6 / (double)f.QuadPart);
}
static void save(int i, int k) {
    char h[64]; DWORD w;
    int n = wsprintfA(h, "@@PIC %s-%c %d\r\n", all[i].name, k ? 'h' : 'w', W * H * 4);
    WriteFile(out, h, n, &w, 0); WriteFile(out, pic[k], W * H * 4, &w, 0); WriteFile(out, "\r\n", 2, &w, 0);
}
void start(void) {
    static G g;
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    compile = (void *)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    seed = 99;
    for (int i = 0; i < 1 << 16; i++) noise[i] = rnd() | rnd() << 24, smooth[i] = (i & 127) * 2 | ((i >> 8) & 127) * 2 << 8 | ((i * 3) & 255) / 2 << 16 | 0xff000000 - ((i & 63) << 24);
    if (make(&g, 1))
        for (int i = 0; i < count; i++) {
            skip = 0;
            draw(&g, i);
            print("%s %s: tolerance %d, %d us", skip ? "skip" : bad ? "BAD " : "done", all[i].name, all[i].tolerance, cost[1]);
            if (!skip && !bad) save(i, 1);
        }
    print("d3dend");
    ExitProcess(0);
}
