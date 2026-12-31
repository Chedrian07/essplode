// SPDX-License-Identifier: GPL-3.0-only
// Draws the same scenes with Microsoft's software renderer (WARP) and with the installed driver, and compares the pictures. Prints to COM1.
// d3d.exe [bmp]: with any argument, differing pictures are written as c:\sf\NAME-{w,h}.bmp.
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
int _fltused;
#pragma function(memcpy, memset)
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
void *memset(void *d, int v, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory"); return r; }
static const GUID iid_tex = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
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
typedef struct { ID3D11Device *d; ID3D11DeviceContext *c; ID3D11Texture2D *rt, *ms, *ds; ID3D11RenderTargetView *rtv, *msv; ID3D11DepthStencilView *dsv; int hw; } G;
static HRESULT (WINAPI *compile)(const void *, SIZE_T, const char *, const D3D_SHADER_MACRO *, ID3DInclude *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **);
static HRESULT bad;
static const char *scene;
static int skip; // the driver says that it does not have what the scene needs
#define OK(x) do { HRESULT e_ = (x); if (e_ < 0 && !bad) { bad = e_; print("%s: line %d failed %x", scene, __LINE__, e_); } } while (0)
static int dumping; // sends the shaders out
static void dump(const char *kind, const void *p, UINT n) {
    char h[128]; DWORD w;
    int k = wsprintfA(h, "@@PIC %s-%s %d\r\n", scene, kind, n);
    WriteFile(out, h, k, &w, 0); WriteFile(out, p, n, &w, 0); WriteFile(out, "\r\n", 2, &w, 0);
}
static ID3DBlob *hlsl(const char *s, const char *entry, const char *t) {
    ID3DBlob *b = 0, *e = 0;
    HRESULT r = compile(s, lstrlenA(s), 0, 0, 0, entry, t, 0, 0, &b, &e);
    if (r < 0) {
        char m[900];
        lstrcpynA(m, e ? ID3D10Blob_GetBufferPointer(e) : "?", 900);
        print("%s: compile %s: %s", scene, t, m);
        bad = r;
    } else if (dumping) dump(entry, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b));
    return b;
}
static UINT seed;
static UINT rnd(void) { return seed = seed * 1664525 + 1013904223, seed >> 8; }
static ID3D11Buffer *buffer(G *g, UINT bind, const void *p, UINT n, D3D11_USAGE u, UINT misc, UINT stride) {
    D3D11_BUFFER_DESC d = {n, u, bind, u == D3D11_USAGE_DYNAMIC ? D3D11_CPU_ACCESS_WRITE : u == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ : 0, misc, stride};
    D3D11_SUBRESOURCE_DATA s = {p};
    ID3D11Buffer *b = 0;
    OK(ID3D11Device_CreateBuffer(g->d, &d, p ? &s : 0, &b));
    return b;
}
static ID3D11Texture2D *tex(G *g, DXGI_FORMAT f, UINT w, UINT h, UINT mips, UINT arr, UINT samples, UINT bind, UINT misc, const void *p, UINT pitch, ID3D11ShaderResourceView **v) {
    D3D11_TEXTURE2D_DESC d = {w, h, mips, arr, f, {samples, 0}, 0, bind, 0, misc};
    D3D11_SUBRESOURCE_DATA s[64];
    const char *q = p;
    UINT bc = (f >= 70 && f <= 84) || f >= 94;
    if (p)
        for (UINT a = 0, i = 0; a < arr; a++)
            for (UINT m = 0; m < mips; m++, i++) {
                UINT pp = pitch >> m, r = bc ? ((h >> m) + 3) / 4 : h >> m;
                if (bc && pp < pitch * 4 / w) pp = pitch * 4 / w;
                if (!r) r = 1;
                s[i] = (D3D11_SUBRESOURCE_DATA){q, pp, pp * r};
                q += pp * r;
            }
    ID3D11Texture2D *t = 0;
    OK(ID3D11Device_CreateTexture2D(g->d, &d, p ? s : 0, &t));
    if (v && t)
        OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, v));
    return t;
}
static UINT noise[1 << 16], smooth[1 << 16]; // 128x128 pictures with room for mips and layers
static void state(G *g, const char *src, const D3D11_INPUT_ELEMENT_DESC *el, UINT nel) {
    ID3DBlob *v = hlsl(src, "vs", "vs_5_0"), *p = hlsl(src, "ps", "ps_5_0");
    if (bad) return;
    ID3D11VertexShader *vs; ID3D11PixelShader *ps; ID3D11InputLayout *l = 0;
    OK(ID3D11Device_CreateVertexShader(g->d, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), 0, &vs));
    OK(ID3D11Device_CreatePixelShader(g->d, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), 0, &ps));
    if (nel) OK(ID3D11Device_CreateInputLayout(g->d, el, nel, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), &l));
    if (bad) return;
    ID3D11DeviceContext_VSSetShader(g->c, vs, 0, 0);
    ID3D11DeviceContext_PSSetShader(g->c, ps, 0, 0);
    ID3D11DeviceContext_IASetInputLayout(g->c, l);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}
#define FULL "struct V { float4 p : SV_Position; float2 t : T; };\nV vs(uint i : SV_VertexID) { V o; o.t = float2(i & 1, i >> 1) * 2; o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 0.5, 1); return o; }\n"
static float border; // green and blue of the border colour (red and alpha are 1)
static void sampler(G *g, UINT slot, D3D11_FILTER f, D3D11_TEXTURE_ADDRESS_MODE a, D3D11_COMPARISON_FUNC c) {
    D3D11_SAMPLER_DESC d = {f, a, a, a, 0, 8, c, {1, border, border, 1}, 0, 100};
    ID3D11SamplerState *s;
    OK(ID3D11Device_CreateSamplerState(g->d, &d, &s));
    ID3D11DeviceContext_PSSetSamplers(g->c, slot, 1, &s);
}
typedef struct { float x, y, z; UINT c; } Vtx;
static const D3D11_INPUT_ELEMENT_DESC vl[] = {{"P", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, 0, 0}, {"C", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, 0, 0}};
#define COLOR "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(float3 p : P, float4 c : C) { V o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v) : SV_Target { return v.c; }\n"
static void both_sides(G *g) {
    D3D11_RASTERIZER_DESC r = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 0, 0};
    ID3D11RasterizerState *s;
    OK(ID3D11Device_CreateRasterizerState(g->d, &r, &s));
    ID3D11DeviceContext_RSSetState(g->c, s);
}
static void tris(G *g, UINT n) {
    static Vtx v[3000];
    for (UINT i = 0; i < n * 3; i++)
        v[i] = (Vtx){(int)(rnd() % 2400) / 1000.f - 1.2f, (int)(rnd() % 2400) / 1000.f - 1.2f, (rnd() % 1000) / 1000.f, rnd() | rnd() << 24};
    ID3D11Buffer *b = buffer(g, D3D11_BIND_VERTEX_BUFFER, v, n * 48, 0, 0, 0);
    UINT s = 16, o = 0;
    ID3D11DeviceContext_IASetVertexBuffers(g->c, 0, 1, &b, &s, &o);
}

static void s_triangles(G *g) { state(g, COLOR, vl, 2); tris(g, 40); ID3D11DeviceContext_Draw(g->c, 120, 0); }
static void s_cull(G *g) {
    D3D11_RASTERIZER_DESC r = {D3D11_FILL_SOLID, D3D11_CULL_FRONT, 1, 0, 0, 0, 1, 1, 0, 0};
    ID3D11RasterizerState *s;
    D3D11_RECT c = {30, 40, 200, 180};
    D3D11_VIEWPORT v = {20.5f, 10, 150, 220, 0.25f, 0.75f};
    OK(ID3D11Device_CreateRasterizerState(g->d, &r, &s));
    state(g, COLOR, vl, 2); tris(g, 40);
    ID3D11DeviceContext_RSSetState(g->c, s); ID3D11DeviceContext_RSSetScissorRects(g->c, 1, &c); ID3D11DeviceContext_RSSetViewports(g->c, 1, &v);
    ID3D11DeviceContext_Draw(g->c, 120, 0);
}
static void depth(G *g, int stencil, int bias) {
    D3D11_DEPTH_STENCIL_DESC d = {1, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS, stencil, 255, 255, {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_INCR_SAT, D3D11_COMPARISON_GREATER_EQUAL}, {D3D11_STENCIL_OP_INVERT, D3D11_STENCIL_OP_DECR, D3D11_STENCIL_OP_INCR, D3D11_COMPARISON_ALWAYS}};
    D3D11_RASTERIZER_DESC r = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, bias, 0, bias ? 1.5f : 0, 1, 0, 0, 0};
    ID3D11RasterizerState *rs; ID3D11DepthStencilState *s;
    OK(ID3D11Device_CreateRasterizerState(g->d, &r, &rs)); OK(ID3D11Device_CreateDepthStencilState(g->d, &d, &s));
    state(g, COLOR, vl, 2); tris(g, 60);
    ID3D11DeviceContext_RSSetState(g->c, rs); ID3D11DeviceContext_OMSetDepthStencilState(g->c, s, 2);
    ID3D11DeviceContext_Draw(g->c, 180, 0);
}
static void s_depth(G *g) { depth(g, 0, 0); }
static void s_stencil(G *g) { depth(g, 1, 0); }
static void s_bias(G *g) { depth(g, 0, 1000); }
static void blend(G *g, D3D11_BLEND s, D3D11_BLEND t, D3D11_BLEND_OP op, UINT mask) {
    D3D11_BLEND_DESC d = {0, 0, {{1, s, t, op, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, mask}}};
    ID3D11BlendState *b;
    float f[4] = {.2f, .4f, .6f, .8f};
    OK(ID3D11Device_CreateBlendState(g->d, &d, &b));
    state(g, COLOR, vl, 2); tris(g, 30);
    ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u);
    ID3D11DeviceContext_Draw(g->c, 90, 0);
}
static void s_alpha(G *g) { blend(g, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, 15); }
static void s_blend2(G *g) { blend(g, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_BLEND_FACTOR, D3D11_BLEND_OP_REV_SUBTRACT, 7); }
static void s_blend3(G *g) { blend(g, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, 13); }
static void textured(G *g, DXGI_FORMAT f, UINT mips, UINT pitch, const void *p, D3D11_FILTER fl, D3D11_TEXTURE_ADDRESS_MODE a, const char *ps) {
    ID3D11ShaderResourceView *v = 0;
    char s[3000];
    tex(g, f, 128, 128, mips, 1, 1, D3D11_BIND_SHADER_RESOURCE, 0, p, pitch, &v);
    lstrcpyA(s, FULL "Texture2D t : register(t0); SamplerState s : register(s0);\n"); lstrcatA(s, ps);
    state(g, s, 0, 0);
    sampler(g, 0, fl, a, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
#define PLAIN "float4 ps(V v) : SV_Target { return t.Sample(s, v.t); }"
#define ZOOM "float4 ps(V v) : SV_Target { return t.Sample(s, v.t * 2.7 - 0.8); }"
static void s_point(G *g) { textured(g, 28, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_linear(G *g) { textured(g, 28, 1, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, ZOOM); }
static void s_mirror(G *g) { textured(g, 87, 8, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_MIRROR, ZOOM); }
static void s_border(G *g) { textured(g, 87, 1, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, ZOOM); }
static void s_white(G *g) { border = 1; textured(g, 87, 1, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, ZOOM); }
static void s_srgb(G *g) { textured(g, 29, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_load(G *g) { textured(g, 28, 4, 512, noise, 0, 1, "float4 ps(V v) : SV_Target { uint w, h, l; t.GetDimensions(0, w, h, l); return t.Load(int3(v.p.xy / 4, 1 + (uint)v.p.x % 3)) * (l / 4.0) * (w / 128.0); }"); }
static void s_gather(G *g) { textured(g, 28, 1, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, "float4 ps(V v) : SV_Target { return v.p.x > 128 ? t.GatherGreen(s, v.t + 0.001) : t.GatherRed(s, v.t + 0.001, int2(2, -1)); }"); }
static void s_level(G *g) { textured(g, 28, 8, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, "float4 ps(V v) : SV_Target { return v.p.x > 128 ? t.SampleLevel(s, v.t, v.p.y / 40) : t.SampleGrad(s, v.t, float2(v.p.y / 3000, 0), float2(0, 0.01)); }"); }
static void s_bc1(G *g) { textured(g, 71, 1, 256, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_bc3(G *g) { textured(g, 77, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_bc5(G *g) { textured(g, 83, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_bc7(G *g) { textured(g, 98, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_r16(G *g) { textured(g, 56, 1, 256, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_a8(G *g) { textured(g, 65, 1, 128, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, "float4 ps(V v) : SV_Target { return t.Sample(s, v.t).aaar; }"); }
static void s_565(G *g) { // optional below feature level 11_1
    UINT u = 0;
    ID3D11Device_CheckFormatSupport(g->d, 85, &u);
    if (!(u & D3D11_FORMAT_SUPPORT_TEXTURE2D)) { skip = 1; return; }
    textured(g, 85, 1, 256, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static const GUID context1 = {0xbb2c6faa, 0xb5fb, 0x4082, {0x8e, 0x6b, 0x38, 0x8b, 0x8c, 0xfa, 0x90, 0xe1}};
static ID3D11DeviceContext1 *c1(G *g) { // Direct3D 11.1's; a driver with the older interface cannot do what the scene wants
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = {0};
    ID3D11DeviceContext1 *c = 0;
    ID3D11Device_CheckFeatureSupport(g->d, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o);
    if (!o.ConstantBufferOffsetting || !o.ClearView || ID3D11DeviceContext_QueryInterface(g->c, &context1, (void **)&c) < 0) skip = 1;
    return c;
}
static void s_cb_offset(G *g) {
    static float k[512 * 4];
    ID3D11DeviceContext1 *c = c1(g); if (!c) return;
    for (int i = 0; i < 2048; i++) k[i] = (rnd() & 255) / 255.f;
    ID3D11Buffer *b = buffer(g, D3D11_BIND_CONSTANT_BUFFER, k, sizeof k, 0, 0, 0), *two[2] = {b, b};
    state(g, "cbuffer A : register(b1) { float4 a[32]; }; cbuffer B : register(b2) { float4 b[32]; };\n" FULL "float4 ps(V v) : SV_Target { return a[(uint)v.p.x / 8] * 0.5 + b[(uint)v.p.y / 8] * 0.5; }", 0, 0); // beyond the part that is bound it reads 0
    for (UINT i = 0; i < 4; i++) {
        D3D11_VIEWPORT w = {(i & 1) * 128.f, (i >> 1) * 128.f, 128, 128, 0, 1};
        UINT from[2] = {i * 16, 480 - i * 48}, n[2] = {32, i & 1 ? 16 : 32};
        ID3D11DeviceContext1_PSSetConstantBuffers1(c, 1, 2, two, from, n);
        ID3D11DeviceContext_RSSetViewports(g->c, 1, &w);
        ID3D11DeviceContext_Draw(g->c, 3, 0);
    }
}
static void s_clearview(G *g) { // Windows does not pass depth views on
    ID3D11DeviceContext1 *c = c1(g); if (!c) return;
    ID3D11RenderTargetView *v;
    D3D11_RECT r[3] = {{10, 10, 100, 60}, {50, 40, 200, 200}, {-20, 220, 300, 300}};
    float a[4] = {1, .5f, .25f, 1}, e[4] = {0, .75f, 1, .5f};
    state(g, COLOR, vl, 2); tris(g, 40);
    ID3D11DeviceContext_OMGetRenderTargets(g->c, 1, &v, 0);
    ID3D11DeviceContext1_ClearView(c, (ID3D11View *)v, a, r, 2);
    ID3D11DeviceContext_Draw(g->c, 120, 0);
    ID3D11DeviceContext1_ClearView(c, (ID3D11View *)v, e, r + 2, 1);
}
static void s_1010102(G *g) { textured(g, 24, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_math(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { float2 p = v.t * 8 - 3.9; float4 r; r.x = frac(sin(p.x) * cos(p.y) + sqrt(abs(p.x))); r.y = saturate(pow(abs(p.y), 1.7) * 0.1 + atan2(p.y, p.x)); r.z = frac(exp2(p.x * 0.3) + log2(abs(p.y) + 1)); r.w = 1; for (int i = 0; i < 5; i++) { if (r.x > 0.6) { r.x *= 0.7; continue; } r.y = lerp(r.y, r.x, 0.3); if (r.y < 0.05) break; } return r + float4(ddx(p.x), ddy(p.y), round(p.x) * 0.01, 0); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_integer(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { uint2 p = (uint2)v.p.xy; uint a = p.x * 2654435761u ^ (p.y << 13), b = reversebits(a) + countbits(p.x * p.y); int c = (int)a >> 5; uint d = firstbithigh(p.x | 1) + firstbitlow(p.y | 256); a = (a / (p.y + 1)) % 255; uint e = f32tof16(p.x * 0.37) ^ (b >> 17); switch (p.x & 3) { case 0: a += 3; break; case 1: a ^= 77; break; case 2: b *= 3; break; default: c = -c; break; } return float4(a & 255, b & 255, (c ^ d) & 255, e & 255) / 255.0; }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_constants(G *g) {
    static float k[64 * 4];
    for (int i = 0; i < 256; i++) k[i] = (rnd() & 255) / 255.f;
    ID3D11Buffer *b = buffer(g, D3D11_BIND_CONSTANT_BUFFER, 0, sizeof k, D3D11_USAGE_DYNAMIC, 0, 0), *u = buffer(g, D3D11_BIND_CONSTANT_BUFFER, k, sizeof k, 0, 0, 0);
    state(g, "cbuffer A : register(b0) { float4 a[64]; }; cbuffer B : register(b3) { float4 b[64]; };\n" FULL "float4 ps(V v) : SV_Target { uint i = (uint)v.p.x / 4; return a[i] * 0.5 + b[(uint)v.p.y / 4] * 0.5; }", 0, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g->c, 0, 1, &b); ID3D11DeviceContext_PSSetConstantBuffers(g->c, 3, 1, &u);
    for (int i = 0; i < 16; i++) { // new contents between draws, each in its own strip
        D3D11_MAPPED_SUBRESOURCE m;
        D3D11_RECT r = {0, i * 16, 256, i * 16 + 16};
        D3D11_VIEWPORT w = {0, i * 16.f, 256, 16, 0, 1};
        OK(ID3D11DeviceContext_Map(g->c, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
        if (bad) return;
        for (int j = 0; j < 256; j++) ((float *)m.pData)[j] = k[(j + i * 7) & 255];
        ID3D11DeviceContext_Unmap(g->c, (ID3D11Resource *)b, 0);
        k[i] = i / 16.f;
        ID3D11DeviceContext_UpdateSubresource(g->c, (ID3D11Resource *)u, 0, 0, k, 0, 0);
        ID3D11DeviceContext_RSSetViewports(g->c, 1, &w);
        ID3D11DeviceContext_Draw(g->c, 3, 0);
    }
}
static void s_instances(G *g) {
    static const D3D11_INPUT_ELEMENT_DESC e[] = {{"P", 0, DXGI_FORMAT_R16G16_SNORM, 0, 0, 0, 0}, {"O", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"C", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 1, 8, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"S", 0, DXGI_FORMAT_R16_UINT, 2, 2, D3D11_INPUT_PER_INSTANCE_DATA, 3}};
    static const short q[] = {-32767, -32767, 32767, -32767, -32767, 32767, 32767, 32767};
    static const USHORT ix[] = {9, 9, 0, 1, 2, 2, 1, 3};
    struct { float x, y; UINT c; } in[50]; USHORT sz[40];
    for (int i = 0; i < 50; i++) in[i].x = (rnd() % 200) / 100.f - 1, in[i].y = (rnd() % 200) / 100.f - 1, in[i].c = rnd() | 0xff000000;
    for (int i = 0; i < 40; i++) sz[i] = 10 + rnd() % 60;
    ID3D11Buffer *b[3] = {buffer(g, 1, q, sizeof q, 0, 0, 0), buffer(g, 1, in, sizeof in, 0, 0, 0), buffer(g, 1, sz, sizeof sz, 0, 0, 0)}, *x = buffer(g, 2, ix, sizeof ix, 0, 0, 0);
    UINT st[3] = {4, 12, 2}, of[3] = {0, 24, 4};
    state(g, "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(float2 p : P, float2 o : O, float4 c : C, uint s : S, uint i : SV_InstanceID) { V v; v.p = float4(p * s * 0.004 + o, i * 0.01, 1); v.c = c * (0.5 + i * 0.01); return v; }\nfloat4 ps(V v) : SV_Target { return v.c; }", e, 4);
    ID3D11DeviceContext_IASetVertexBuffers(g->c, 0, 3, b, st, of); ID3D11DeviceContext_IASetIndexBuffer(g->c, x, DXGI_FORMAT_R16_UINT, 2);
    both_sides(g); ID3D11DeviceContext_DrawIndexedInstanced(g->c, 6, 30, 1, 0, 5);
}
static void s_lines(G *g) {
    state(g, COLOR, vl, 2); tris(g, 30);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); ID3D11DeviceContext_Draw(g->c, 20, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST); ID3D11DeviceContext_Draw(g->c, 60, 20);
}
static void s_mips(G *g) {
    ID3D11ShaderResourceView *v = 0; ID3D11Texture2D *t = tex(g, 28, 128, 128, 0, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, D3D11_RESOURCE_MISC_GENERATE_MIPS, 0, 0, &v);
    if (bad) return;
    ID3D11DeviceContext_UpdateSubresource(g->c, (ID3D11Resource *)t, 0, 0, smooth, 512, 0);
    ID3D11DeviceContext_GenerateMips(g->c, v);
    state(g, FULL "Texture2D t; float4 ps(V v) : SV_Target { uint l = (uint)v.p.y / 32; return t.Load(int3((uint2(v.p.xy) / 2) >> l, l)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_copies(G *g) {
    ID3D11ShaderResourceView *v[2] = {0}; ID3D11Texture2D *a = tex(g, 28, 128, 128, 2, 2, 1, 8, 0, noise, 512, &v[0]), *b = tex(g, 28, 128, 128, 2, 2, 1, 8, 0, 0, 0, &v[1]);
    if (bad) return;
    D3D11_BOX x = {13, 7, 0, 90, 101, 1}, y = {3, 5, 0, 40, 60, 1};
    ID3D11DeviceContext_CopyResource(g->c, (ID3D11Resource *)b, (ID3D11Resource *)a);
    ID3D11DeviceContext_CopySubresourceRegion(g->c, (ID3D11Resource *)b, 2, 20, 9, 0, (ID3D11Resource *)a, 0, &x);
    ID3D11DeviceContext_CopySubresourceRegion(g->c, (ID3D11Resource *)b, 1, 0, 0, 0, (ID3D11Resource *)a, 3, 0);
    ID3D11DeviceContext_UpdateSubresource(g->c, (ID3D11Resource *)b, 3, &y, smooth, 200, 0);
    state(g, FULL "Texture2DArray t; float4 ps(V v) : SV_Target { uint2 p = v.p.xy; return t.Load(int4(p & 127, p.x >> 7, p.y >> 7)) ; }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v[1]); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cube(G *g) {
    ID3D11ShaderResourceView *v = 0; tex(g, 28, 64, 64, 1, 6, 1, 8, D3D11_RESOURCE_MISC_TEXTURECUBE, smooth, 256, &v);
    state(g, FULL "TextureCube t; SamplerState s; float4 ps(V v) : SV_Target { float3 a = float3(v.t * 2.75 - 1.4, 1); uint q = ((uint)v.p.x / 64 + (uint)v.p.y / 64 * 4) % 6; if (q & 1) a.z = -1; return t.SampleLevel(s, q < 2 ? a : q < 4 ? a.zxy : a.yzx, 0); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, 1);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_volume(G *g) {
    D3D11_TEXTURE3D_DESC d = {32, 32, 16, 1, 28, 0, 8}; D3D11_SUBRESOURCE_DATA i = {smooth, 128, 4096}; ID3D11Texture3D *t; ID3D11ShaderResourceView *v = 0;
    OK(ID3D11Device_CreateTexture3D(g->d, &d, &i, &t)); if (bad) return;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    state(g, FULL "Texture3D t; SamplerState s; float4 ps(V v) : SV_Target { return t.Sample(s, float3(v.t, v.t.x * v.t.y)); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, 1);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_shadow(G *g) {
    D3D11_TEXTURE2D_DESC d = {128, 128, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, 0, D3D11_BIND_DEPTH_STENCIL | 8}; ID3D11Texture2D *t; ID3D11DepthStencilView *z; ID3D11ShaderResourceView *v;
    D3D11_DEPTH_STENCIL_VIEW_DESC zd = {DXGI_FORMAT_D32_FLOAT, D3D11_DSV_DIMENSION_TEXTURE2D}; D3D11_SHADER_RESOURCE_VIEW_DESC vd = {DXGI_FORMAT_R32_FLOAT, D3D11_SRV_DIMENSION_TEXTURE2D};
    D3D11_VIEWPORT w = {0, 0, 128, 128, 0, 1}, f = {0, 0, 256, 256, 0, 1};
    vd.Texture2D.MipLevels = 1;
    OK(ID3D11Device_CreateTexture2D(g->d, &d, 0, &t)); if (bad) return;
    OK(ID3D11Device_CreateDepthStencilView(g->d, (ID3D11Resource *)t, &zd, &z)); OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, &vd, &v)); if (bad) return;
    ID3D11DeviceContext_ClearDepthStencilView(g->c, z, 1, 1, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 0, 0, z); ID3D11DeviceContext_RSSetViewports(g->c, 1, &w);
    state(g, COLOR, vl, 2); tris(g, 20); ID3D11DeviceContext_PSSetShader(g->c, 0, 0, 0);
    ID3D11DeviceContext_Draw(g->c, 60, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0); ID3D11DeviceContext_RSSetViewports(g->c, 1, &f);
    state(g, FULL "Texture2D t; SamplerComparisonState s; float4 ps(V v) : SV_Target { return float4(t.SampleCmpLevelZero(s, v.t, 0.5), t.Load(int3(v.p.xy / 2, 0)).x, 0, 1); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_LESS_EQUAL);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_compute(G *g) {
    static UINT in[4096];
    for (int i = 0; i < 4096; i++) in[i] = rnd();
    ID3D11Buffer *a = buffer(g, 8, in, sizeof in, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16), *b = buffer(g, D3D11_BIND_UNORDERED_ACCESS | 8, 0, 4096 * 4, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0);
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER, {{0, 4096, D3D11_BUFFER_UAV_FLAG_RAW}}}; D3D11_SHADER_RESOURCE_VIEW_DESC rd = {DXGI_FORMAT_R32_TYPELESS, D3D11_SRV_DIMENSION_BUFFEREX};
    rd.BufferEx.NumElements = 4096, rd.BufferEx.Flags = 1;
    ID3D11ShaderResourceView *av = 0, *bv = 0, *tv = 0; ID3D11UnorderedAccessView *u[2] = {0}, *none[2] = {0}; ID3D11ComputeShader *cs;
    ID3D11Texture2D *t = tex(g, 28, 256, 256, 1, 1, 1, D3D11_BIND_UNORDERED_ACCESS | 8, 0, 0, 0, &tv);
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)a, 0, &av)); OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)b, &rd, &bv));
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)b, &ud, &u[0])); OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)t, 0, &u[1]));
    ID3DBlob *c = hlsl("struct S { uint a; uint3 b; }; StructuredBuffer<S> i; RWByteAddressBuffer o : register(u0); RWTexture2D<unorm float4> t : register(u1); groupshared uint sum[64];\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID, uint g : SV_GroupIndex) { sum[g] = i[p.x * 4 + p.y].a; GroupMemoryBarrierWithGroupSync(); uint s = 0; for (uint k = 0; k < 64; k++) s += sum[k] * (k + 1); uint n = p.x + p.y * 64, old; if (n < 4096) o.Store(n * 4, s ^ i[n & 1023].b.y); o.InterlockedAdd((n & 15) * 4, 1, old); t[p.xy] = float4((s >> uint3(0, 8, 16) & 255) / 255.0, 1); }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    UINT zero[4] = {0}; float fz[4] = {.5f, .25f, 1, 1};
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g->c, u[0], zero); ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g->c, u[1], fz);
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetShaderResources(g->c, 0, 1, &av); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 8, 8, 1); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, none, 0);
    ID3D11ShaderResourceView *rv[2] = {bv, tv};
    state(g, FULL "ByteAddressBuffer b; Texture2D t : register(t1); float4 ps(V v) : SV_Target { uint2 p = v.p.xy; uint x = b.Load(((p.x / 4 + p.y / 4 * 64) & 4095) * 4); return p.x < 64 ? t.Load(int3(p, 0)) : float4(x & 255, x >> 8 & 255, x >> 16 & 255, x >> 24) / 255.0; }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 2, rv); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_msaa(G *g) {
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->msv, 0);
    float c[4] = {0, 0, .3f, 1};
    ID3D11DeviceContext_ClearRenderTargetView(g->c, g->msv, c);
    state(g, COLOR, vl, 2); tris(g, 12); ID3D11DeviceContext_Draw(g->c, 36, 0);
    ID3D11DeviceContext_ResolveSubresource(g->c, (ID3D11Resource *)g->rt, 0, (ID3D11Resource *)g->ms, 0, 28);
}
static void s_targets(G *g) {
    ID3D11ShaderResourceView *v[3] = {0}; ID3D11RenderTargetView *r[3] = {0};
    ID3D11Texture2D *t[3] = {tex(g, 10, 256, 256, 1, 1, 1, 0x28, 0, 0, 0, &v[0]), tex(g, 24, 256, 256, 1, 1, 1, 0x28, 0, 0, 0, &v[1]), tex(g, 42, 256, 256, 1, 1, 1, 0x28, 0, 0, 0, &v[2])};
    for (int i = 0; i < 3; i++) OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t[i], 0, &r[i]));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 3, r, 0);
    state(g, FULL "struct O { float4 a : SV_Target0; float4 b : SV_Target1; uint c : SV_Target2; }; O ps(V v) { O o; o.a = float4(v.t * 3 - 1, v.t.x * v.t.y * 100, -1); o.b = float4(v.t, 1 - v.t.x, 0.6); o.c = (uint)v.p.x * 1000003 + (uint)v.p.y; return o; }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0); ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2D a : register(t0); Texture2D b : register(t1); Texture2D<uint> c : register(t2); float4 ps(V v) : SV_Target { int3 p = int3(v.p.xy, 0); uint x = c.Load(p); return p.x < 85 ? frac(a.Load(p)) : p.x < 170 ? b.Load(p) : float4(x & 255, x >> 8 & 255, x >> 16 & 255, 255) / 255.0; }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 3, v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_indirect(G *g) {
    UINT a[12] = {7, 7, 7, 60, 1, 30, 0, 0};
    ID3D11Buffer *b = buffer(g, 0, a, sizeof a, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0);
    state(g, COLOR, vl, 2); tris(g, 40); ID3D11DeviceContext_DrawInstancedIndirect(g->c, b, 12);
}
static void s_queries(G *g) {
    D3D11_QUERY_DESC d = {D3D11_QUERY_OCCLUSION}, e = {D3D11_QUERY_EVENT}; ID3D11Query *q, *r; UINT64 n = 0; BOOL done = 0;
    OK(ID3D11Device_CreateQuery(g->d, &d, &q)); OK(ID3D11Device_CreateQuery(g->d, &e, &r)); if (bad) return;
    state(g, FULL "float4 ps(V v) : SV_Target { if (v.p.x > 100) discard; return 1; }", 0, 0);
    ID3D11DeviceContext_Begin(g->c, (ID3D11Asynchronous *)q); ID3D11DeviceContext_Draw(g->c, 3, 0); ID3D11DeviceContext_End(g->c, (ID3D11Asynchronous *)q); ID3D11DeviceContext_End(g->c, (ID3D11Asynchronous *)r);
    for (int i = 0; i < 3000 && ID3D11DeviceContext_GetData(g->c, (ID3D11Asynchronous *)q, &n, 8, 0) != S_OK; i++) Sleep(1);
    while (ID3D11DeviceContext_GetData(g->c, (ID3D11Asynchronous *)r, &done, 4, 0) == S_FALSE) Sleep(1);
    float c[4] = {(n & 255) / 255.f, (n >> 8 & 255) / 255.f, (n >> 16) / 255.f, done};
    ID3D11DeviceContext_ClearRenderTargetView(g->c, g->rtv, c);
}
#define PASS "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(float3 p : P, float4 c : C) { V o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v) : SV_Target { return v.c; }\n"
static void geometry(G *g, const char *src, D3D11_PRIMITIVE_TOPOLOGY t, UINT n, UINT instances) {
    static char s[6000];
    lstrcpyA(s, PASS); lstrcatA(s, src);
    ID3D11GeometryShader *x; state(g, s, vl, 2); tris(g, 20); ID3DBlob *b = hlsl(s, "gs", "gs_5_0"); if (bad) return;
    OK(ID3D11Device_CreateGeometryShader(g->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), 0, &x)); if (bad) return;
    both_sides(g); ID3D11DeviceContext_GSSetShader(g->c, x, 0, 0); ID3D11DeviceContext_IASetPrimitiveTopology(g->c, t); ID3D11DeviceContext_DrawInstanced(g->c, n, instances, 0, 0);
}
static void s_geometry(G *g) { geometry(g, "[maxvertexcount(4)] void gs(point V i[1], inout TriangleStream<V> o) { for (uint k = 0; k < 4; k++) { V v = i[0]; v.p.xy += float2(k & 1, k >> 1) * 0.1; v.c.r = k / 3.0; o.Append(v); } }", 1, 30, 1); }
static void s_gs_cut(G *g) { geometry(g, "[maxvertexcount(12)] void gs(triangle V i[3], uint id : SV_PrimitiveID, inout TriangleStream<V> o) { if (id % 5 == 4) return; for (uint k = 0; k < 3; k++) { float4 m = (i[0].p + i[1].p + i[2].p) / 3; for (uint j = 0; j < 3; j++) { V v = i[(j + k) % 3]; v.p.xy = lerp(v.p.xy, m.xy, 0.25 * k); v.c.g = frac(id * 0.37); o.Append(v); } o.RestartStrip(); } }", 4, 36, 1); }
static void s_gs_strip(G *g) { geometry(g, "[maxvertexcount(4)] void gs(triangle V i[3], uint id : SV_PrimitiveID, inout TriangleStream<V> o) { for (uint j = 0; j < 3; j++) { V v = i[j]; v.p.xy *= 0.8; v.c.rgb = frac(id * float3(0.31, 0.17, 0.71) + j * 0.1); o.Append(v); } }", 5, 14, 1); }
static void s_gs_lines(G *g) { geometry(g, "[maxvertexcount(4)] void gs(line V i[2], inout TriangleStream<V> o) { float2 d = normalize(i[1].p.xy - i[0].p.xy + 0.0001); d = float2(-d.y, d.x) * 0.02; for (uint k = 0; k < 4; k++) { V v = i[k >> 1]; v.p.xy += k & 1 ? d : -d; o.Append(v); } }", 3, 25, 1); }
static void s_gs_adjacent(G *g) { geometry(g, "[maxvertexcount(6)] void gs(triangleadj V i[6], inout TriangleStream<V> o) { for (uint k = 0; k < 6; k++) { V v = i[k]; v.p.xy *= 0.7; v.c.b = k / 5.0; o.Append(v); if (k == 2) o.RestartStrip(); } }", 12, 60, 1); }
static void s_gs_instances(G *g) { geometry(g, "cbuffer A { float4 unused; }; [instance(3)][maxvertexcount(3)] void gs(triangle V i[3], uint n : SV_GSInstanceID, inout TriangleStream<V> o) { for (uint j = 0; j < 3; j++) { V v = i[j]; v.p.xy = v.p.xy * 0.4 + float2(n * 0.6 - 0.6, n * 0.3 - 0.3); v.c.a = n / 2.0; o.Append(v); } }", 4, 30, 2); }
static void tess(G *g, const char *src, UINT points, UINT n) {
    static char s[6000];
    lstrcpyA(s, PASS); lstrcatA(s, src);
    ID3D11HullShader *x; ID3D11DomainShader *y; state(g, s, vl, 2); tris(g, 10); ID3DBlob *a = hlsl(s, "hs", "hs_5_0"), *b = hlsl(s, "ds", "ds_5_0"); if (bad) return;
    OK(ID3D11Device_CreateHullShader(g->d, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), 0, &x)); OK(ID3D11Device_CreateDomainShader(g->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), 0, &y)); if (bad) return;
    both_sides(g); ID3D11DeviceContext_HSSetShader(g->c, x, 0, 0); ID3D11DeviceContext_DSSetShader(g->c, y, 0, 0); ID3D11DeviceContext_IASetPrimitiveTopology(g->c, 32 + points); ID3D11DeviceContext_Draw(g->c, n, 0);
}
#define TRI(part, e, i) "struct K { float e[3] : SV_TessFactor; float i : SV_InsideTessFactor; };\nK pc(InputPatch<V, 3> p, uint id : SV_PrimitiveID) { K k; " e " k.i = " i "; return k; }\n[domain(\"tri\")][partitioning(\"" part "\")][outputtopology(\"triangle_cw\")][outputcontrolpoints(3)][patchconstantfunc(\"pc\")] V hs(InputPatch<V, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }\n[domain(\"tri\")] V ds(K k, float3 b : SV_DomainLocation, const OutputPatch<V, 3> p) { V o; o.p = p[0].p * b.x + p[1].p * b.y + p[2].p * b.z; o.p.xy += sin(b.xy * 9) * 0.05; o.c = p[0].c * b.x + p[1].c * b.y + p[2].c * b.z; o.c.r = frac(b.x * 7); return o; }"
static void s_tessellation(G *g) { tess(g, TRI("integer", "k.e[0] = k.e[1] = k.e[2] = 5;", "4"), 3, 30); }
static void s_ts_odd(G *g) { tess(g, TRI("fractional_odd", "k.e[0] = 1 + id * 0.7; k.e[1] = 3.4; k.e[2] = 8.8;", "2.3 + id"), 3, 30); }
static void s_ts_even(G *g) { tess(g, TRI("fractional_even", "k.e[0] = 2.6; k.e[1] = id == 3 ? 0 : 5.1; k.e[2] = 64;", "7.9"), 3, 30); }
static void s_ts_quad(G *g) { tess(g, "struct K { float e[4] : SV_TessFactor; float i[2] : SV_InsideTessFactor; float4 t : T; };\nK pc(InputPatch<V, 4> p) { K k; k.e[0] = 3; k.e[1] = 6; k.e[2] = 2; k.e[3] = 9; k.i[0] = 5; k.i[1] = 4; k.t = p[0].c; return k; }\n[domain(\"quad\")][partitioning(\"integer\")][outputtopology(\"triangle_ccw\")][outputcontrolpoints(4)][patchconstantfunc(\"pc\")] V hs(InputPatch<V, 4> p, uint i : SV_OutputControlPointID) { V o = p[i]; o.p.xy = o.p.xy * 0.2 + float2((i ^ (i >> 1)) & 1, i >> 1) - 0.5; return o; }\n[domain(\"quad\")] V ds(K k, float2 u : SV_DomainLocation, const OutputPatch<V, 4> p) { V o; o.p = lerp(lerp(p[0].p, p[1].p, u.x), lerp(p[3].p, p[2].p, u.x), u.y); o.p.xy += sin(u.yx * 11) * 0.04; o.c = float4(u, k.t.x, 1); return o; }", 4, 8); }
static void format(G *g, DXGI_FORMAT f) {
    ID3D11Texture2D *t = tex(g, f, 128, 128, 1, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, 0);
    if (bad) return;
    ID3D11RenderTargetView *r = 0; ID3D11ShaderResourceView *v = 0;
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t, 0, &r));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &r, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { float2 p = v.t * 2 - 0.5; return float4(0.25 + 0.5 * frac(p.x), 0.25 + 0.5 * frac(p.y), 0.75, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(V v) : SV_Target { return float4(t.Sample(s, v.t).rgb, 1); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_rt_r8(G *g) { format(g, DXGI_FORMAT_R8_UNORM); }
static void s_rt_r8g8(G *g) { format(g, DXGI_FORMAT_R8G8_UNORM); }
static void s_rt_r16f(G *g) { format(g, DXGI_FORMAT_R16_FLOAT); }
static void s_rt_r16g16f(G *g) { format(g, DXGI_FORMAT_R16G16_FLOAT); }
static void s_rt_r16g16(G *g) { format(g, DXGI_FORMAT_R16G16_UNORM); }
static void s_rt_r32f(G *g) { format(g, DXGI_FORMAT_R32_FLOAT); }
static void s_rt_r32g32f(G *g) { format(g, DXGI_FORMAT_R32G32_FLOAT); }
static void s_rt_r11g11b10(G *g) { format(g, DXGI_FORMAT_R11G11B10_FLOAT); }
static void s_rt_r16g16b16a16(G *g) { format(g, DXGI_FORMAT_R16G16B16A16_UNORM); }
static void s_rt_snorm(G *g) { format(g, DXGI_FORMAT_R8G8B8A8_SNORM); }
static void s_rt_bgr_srgb(G *g) { format(g, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB); }
static void s_rt_srgb(G *g) { format(g, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB); }
static void s_bc2(G *g) { textured(g, DXGI_FORMAT_BC2_UNORM, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_bc4(G *g) { textured(g, DXGI_FORMAT_BC4_UNORM, 1, 256, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, PLAIN); }
static void s_bc6h(G *g) { textured(g, DXGI_FORMAT_BC6H_UF16, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, "float4 ps(V v) : SV_Target { float4 c = t.Sample(s, v.t * 2.3 - 0.65); return float4(c.r == c.r ? saturate(c.r) : 0.0, c.g == c.g ? saturate(c.g) : 0.0, c.b == c.b ? saturate(c.b) : 0.0, 1); }"); }
static void s_bc1_mips(G *g) {
    ID3D11ShaderResourceView *v = 0;
    tex(g, DXGI_FORMAT_BC1_UNORM, 128, 128, 6, 1, 1, D3D11_BIND_SHADER_RESOURCE, 0, noise, 256, &v);
    if (bad) return;
    state(g, FULL "Texture2D t; SamplerState s; float4 ps(V v) : SV_Target { uint l = (uint)v.p.y / 43; return t.SampleLevel(s, v.t * 2.3 - 0.65, (float)l); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_array(G *g) {
    static UINT a[5 * (64 * 64 + 32 * 32 + 16 * 16)];
    for (int i = 0; i < (int)(sizeof a / sizeof *a); i++) a[i] = rnd();
    ID3D11ShaderResourceView *v = 0;
    tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 3, 5, 1, D3D11_BIND_SHADER_RESOURCE, 0, a, 256, &v);
    if (bad) return;
    state(g, FULL "Texture2DArray t; SamplerState s; float4 ps(V v) : SV_Target { uint l = (uint)v.p.x / 52, m = (uint)v.p.y / 86; return t.SampleLevel(s, float3(v.t * 2.7 - 0.85, (float)l), (float)m); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cubearray(G *g) {
    static UINT a[12 * 32 * 32];
    for (int i = 0; i < (int)(sizeof a / sizeof *a); i++) a[i] = rnd();
    ID3D11ShaderResourceView *v = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 12, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_TEXTURECUBE, a, 128, 0);
    if (bad) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_SRV_DIMENSION_TEXTURECUBEARRAY};
    d.TextureCubeArray.MipLevels = 1, d.TextureCubeArray.NumCubes = 2;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, &d, &v));
    if (bad) return;
    state(g, FULL "TextureCubeArray t; SamplerState s; float4 ps(V v) : SV_Target { float3 p = float3(v.t * 2.3 - 0.65, v.p.y > 128 ? -1.0 : 1.0); return t.SampleLevel(s, float4(p, v.p.x > 128 ? 1.0 : 0.0), 0); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_tex1d(G *g) {
    D3D11_TEXTURE1D_DESC d = {128, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA i = {noise, 0, 0};
    ID3D11Texture1D *t = 0; ID3D11ShaderResourceView *v = 0;
    OK(ID3D11Device_CreateTexture1D(g->d, &d, &i, &t)); if (bad) return;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v)); if (bad) return;
    state(g, FULL "Texture1D t; SamplerState s; float4 ps(V v) : SV_Target { return t.SampleLevel(s, v.t.x * 1.6 - 0.301, 0); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_tex1darray(G *g) {
    D3D11_TEXTURE1D_DESC d = {64, 1, 4, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA i[4];
    for (int k = 0; k < 4; k++) i[k] = (D3D11_SUBRESOURCE_DATA){(const char *)noise + k * 256, 0, 0};
    ID3D11Texture1D *t = 0; ID3D11ShaderResourceView *v = 0;
    OK(ID3D11Device_CreateTexture1D(g->d, &d, i, &t)); if (bad) return;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v)); if (bad) return;
    state(g, FULL "Texture1DArray t; SamplerState s; float4 ps(V v) : SV_Target { return t.SampleLevel(s, float2(v.t.x * 1.6 - 0.30101, floor(v.p.y / 64)), 0); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_subviews(G *g) {
    static UINT a[4 * (64 * 64 + 32 * 32 + 16 * 16)];
    for (int i = 0; i < (int)(sizeof a / sizeof *a); i++) a[i] = rnd();
    ID3D11ShaderResourceView *v = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 3, 4, 1, D3D11_BIND_SHADER_RESOURCE, 0, a, 256, 0);
    if (bad) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_SRV_DIMENSION_TEXTURE2DARRAY};
    d.Texture2DArray.MostDetailedMip = 1, d.Texture2DArray.MipLevels = 1, d.Texture2DArray.FirstArraySlice = 1, d.Texture2DArray.ArraySize = 2;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, &d, &v));
    if (bad) return;
    state(g, FULL "Texture2DArray t; SamplerState s; float4 ps(V v) : SV_Target { return t.SampleLevel(s, float3(v.t * 2.7 - 0.85, v.p.x > 128 ? 1.0 : 0.0), 0); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_typeless(G *g) {
    ID3D11ShaderResourceView *v = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_TYPELESS, 128, 128, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE, 0, noise, 512, 0);
    if (bad) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, D3D11_SRV_DIMENSION_TEXTURE2D};
    d.Texture2D.MipLevels = 1;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, &d, &v));
    if (bad) return;
    state(g, FULL "Texture2D t; SamplerState s; float4 ps(V v) : SV_Target { return t.Sample(s, v.t * 2.3 - 0.65); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void typedbuf(G *g, DXGI_FORMAT f, const char *t, const void *p, UINT elems, UINT bytes) {
    ID3D11Buffer *b = buffer(g, D3D11_BIND_SHADER_RESOURCE, p, bytes, 0, 0, 0);
    if (bad) return;
    ID3D11ShaderResourceView *v = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {f, D3D11_SRV_DIMENSION_BUFFER};
    d.Buffer.NumElements = elems;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)b, &d, &v));
    if (bad) return;
    char s[1200];
    lstrcpyA(s, FULL "Buffer<"); lstrcatA(s, t); lstrcatA(s, "> b : register(t0);\nfloat4 ps(V v) : SV_Target { ");
    lstrcatA(s, t[0] == 'u' ? "uint i = ((uint)v.p.y * 256 + (uint)v.p.x) & 511; uint x = b.Load(i); return float4(x & 255, x >> 8 & 255, x >> 16 & 255, 255) / 255.0; }" : "uint i = ((uint)v.p.y * 256 + (uint)v.p.x) & 255; return b.Load(i); }");
    state(g, s, 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_buf_f4(G *g) {
    static float a[256 * 4];
    for (int i = 0; i < 256 * 4; i++) a[i] = (rnd() & 255) / 255.f;
    typedbuf(g, DXGI_FORMAT_R32G32B32A32_FLOAT, "float4", a, 256, sizeof a);
}
static void s_buf_u8(G *g) {
    static UINT a[256];
    for (int i = 0; i < 256; i++) a[i] = rnd();
    typedbuf(g, DXGI_FORMAT_R8G8B8A8_UNORM, "float4", a, 256, sizeof a);
}
static void s_buf_u16(G *g) {
    static USHORT a[512];
    for (int i = 0; i < 512; i++) a[i] = rnd();
    typedbuf(g, DXGI_FORMAT_R16_UINT, "uint", a, 512, sizeof a);
}
static void s_rt_mip(G *g) {
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 128, 128, 3, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, 0);
    if (bad) return;
    ID3D11RenderTargetView *r = 0; ID3D11ShaderResourceView *v = 0;
    D3D11_RENDER_TARGET_VIEW_DESC d = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D};
    d.Texture2D.MipSlice = 1;
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t, &d, &r));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &r, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(v.t, 0.5, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2D t; float4 ps(V v) : SV_Target { return t.Load(int3(v.p.xy / 4, 1)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_rt_layer(G *g) {
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 4, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, 0);
    if (bad) return;
    ID3D11RenderTargetView *r = 0; ID3D11ShaderResourceView *v = 0;
    D3D11_RENDER_TARGET_VIEW_DESC d = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2DARRAY};
    d.Texture2DArray.FirstArraySlice = 2, d.Texture2DArray.ArraySize = 1;
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t, &d, &r));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &r, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.5, v.t.y, 0.75, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2DArray t; float4 ps(V v) : SV_Target { return t.Load(int4(v.p.xy / 4, 2, 0)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_rt_slice3d(G *g) {
    D3D11_TEXTURE3D_DESC d = {64, 64, 8, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture3D *t = 0; ID3D11RenderTargetView *r = 0; ID3D11ShaderResourceView *v = 0;
    OK(ID3D11Device_CreateTexture3D(g->d, &d, 0, &t)); if (bad) return;
    D3D11_RENDER_TARGET_VIEW_DESC rd = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE3D};
    rd.Texture3D.FirstWSlice = 2, rd.Texture3D.WSize = 1;
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t, &rd, &r));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &r, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(v.t.x, 0.75, v.t.y, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture3D t; float4 ps(V v) : SV_Target { return t.Load(int4(v.p.xy / 4, 2, 0)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_bc1_box(G *g) {
    static UINT a[640];
    for (int i = 0; i < 640; i++) a[i] = rnd();
    ID3D11ShaderResourceView *v = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_BC1_UNORM, 128, 128, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE, 0, noise, 256, &v);
    if (bad) return;
    D3D11_BOX b = {16, 16, 0, 96, 80, 1};
    ID3D11DeviceContext_UpdateSubresource(g->c, (ID3D11Resource *)t, 0, &b, a, 160, 0);
    state(g, FULL "Texture2D t; SamplerState s; float4 ps(V v) : SV_Target { return t.Sample(s, v.t * 2.3 - 0.65); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_NEVER);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_map_pieces(G *g) {
    ID3D11Buffer *b = buffer(g, D3D11_BIND_VERTEX_BUFFER, 0, 4 * 45 * sizeof(Vtx), D3D11_USAGE_DYNAMIC, 0, 0);
    if (bad) return;
    UINT stride = sizeof(Vtx), offset = 0;
    state(g, COLOR, vl, 2); both_sides(g);
    ID3D11DeviceContext_IASetVertexBuffers(g->c, 0, 1, &b, &stride, &offset);
    for (int p = 0; p < 4; p++) {
        D3D11_MAPPED_SUBRESOURCE m;
        OK(ID3D11DeviceContext_Map(g->c, (ID3D11Resource *)b, 0, p ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m));
        if (bad) return;
        Vtx *v = (Vtx *)((char *)m.pData + p * 45 * sizeof(Vtx));
        for (int i = 0; i < 45; i++)
            v[i] = (Vtx){(int)(rnd() % 2400) / 1000.f - 1.2f, (int)(rnd() % 2400) / 1000.f - 1.2f, (rnd() % 1000) / 1000.f, rnd() | rnd() << 24};
        ID3D11DeviceContext_Unmap(g->c, (ID3D11Resource *)b, 0);
        ID3D11DeviceContext_Draw(g->c, 45, p * 45);
    }
}
static void s_copy_buffer(G *g) {
    static UINT a[256], b[256];
    for (int i = 0; i < 256; i++) a[i] = rnd(), b[i] = rnd();
    ID3D11Buffer *s = buffer(g, 0, a, sizeof a, 0, 0, 0), *d = buffer(g, D3D11_BIND_SHADER_RESOURCE, b, sizeof b, 0, 0, 0);
    if (bad) return;
    ID3D11ShaderResourceView *v = 0;
    D3D11_BOX box = {128, 0, 0, 768, 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g->c, (ID3D11Resource *)d, 0, 160, 0, 0, (ID3D11Resource *)s, 0, &box);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R32_UINT, D3D11_SRV_DIMENSION_BUFFER};
    sd.Buffer.NumElements = 256;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)d, &sd, &v));
    if (bad) return;
    state(g, FULL "Buffer<uint> b : register(t0); float4 ps(V v) : SV_Target { uint i = ((uint)v.p.y * 256 + (uint)v.p.x) & 255; uint x = b.Load(i); return float4(x & 255, x >> 8 & 255, x >> 16 & 255, x >> 24 & 255) / 255.0; }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_append(G *g) {
    ID3D11Buffer *a = buffer(g, D3D11_BIND_UNORDERED_ACCESS, 0, 64 * 16, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    ID3D11Buffer *n = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 16, 0, 0, 0);
    if (bad) return;
    ID3D11UnorderedAccessView *u = 0; ID3D11ShaderResourceView *v = 0; ID3D11ComputeShader *cs = 0;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER};
    ud.Buffer.NumElements = 64, ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)a, &ud, &u));
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R32_UINT, D3D11_SRV_DIMENSION_BUFFER};
    sd.Buffer.NumElements = 4;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)n, &sd, &v));
    ID3DBlob *c = hlsl("AppendStructuredBuffer<float4> a : register(u0);\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID) { if (p.x + p.y < 9) a.Append(float4((float2)p.xy, 0, 1)); }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs));
    if (bad) return;
    UINT zero[4] = {0}; ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g->c, u, zero);
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &none, 0);
    ID3D11DeviceContext_CopyStructureCount(g->c, n, 0, u);
    state(g, FULL "Buffer<uint> b : register(t0); float4 ps(V v) : SV_Target { uint n = b.Load(0); return float4((n & 255) / 255.0, (n >> 8) / 255.0, v.t.x, 1); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_mrt_blend(G *g) {
    ID3D11Texture2D *t[4]; ID3D11RenderTargetView *r[4] = {0}; ID3D11ShaderResourceView *v[4] = {0};
    for (int i = 0; i < 4; i++) {
        t[i] = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, &v[i]);
        if (bad) return;
        OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t[i], 0, &r[i]));
        if (bad) return;
    }
    D3D11_BLEND_DESC bd = {0, 1, {
        {1, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, 15},
        {1, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 15},
        {1, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15},
        {1, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, 15}}};
    float c[4][4] = {{.2f, .3f, .4f, .5f}, {.1f, .5f, .2f, .7f}, {.8f, .2f, .6f, .4f}, {.3f, .6f, .9f, .25f}}, f[4] = {0};
    ID3D11BlendState *b;
    OK(ID3D11Device_CreateBlendState(g->d, &bd, &b)); if (bad) return;
    for (int i = 0; i < 4; i++) ID3D11DeviceContext_ClearRenderTargetView(g->c, r[i], c[i]);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 4, r, 0);
    state(g, FULL "struct O { float4 a : SV_Target0; float4 b : SV_Target1; float4 c : SV_Target2; float4 d : SV_Target3; }; O ps(V v) { O o; o.a = float4(v.t, 0.6, 0.75); o.b = o.a; o.c = o.a; o.d = o.a; return o; }", 0, 0);
    ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u); ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2D a : register(t0); Texture2D b : register(t1); Texture2D c : register(t2); Texture2D d : register(t3); float4 ps(V v) : SV_Target { int3 p = int3(v.p.xy, 0); return float4(a.Load(p).r, b.Load(p).g, c.Load(p).b, d.Load(p).a); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 4, v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_dual(G *g) {
    D3D11_BLEND_DESC bd = {0, 0, {{1, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_OP_ADD, 15}}};
    ID3D11BlendState *b; float f[4] = {0};
    OK(ID3D11Device_CreateBlendState(g->d, &bd, &b)); if (bad) return;
    state(g, FULL "struct O { float4 a : SV_Target0; float4 b : SV_Target1; }; O ps(V v) { O o; o.a = float4(v.t, 0.25, 1); o.b = float4(0.25 + 0.5 * v.t.x, 0.25 + 0.5 * v.t.y, 0.5, 1); return o; }", 0, 0);
    ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_a2c(G *g) {
    D3D11_BLEND_DESC bd = {1, 0, {{1, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15}}};
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 1, 0};
    ID3D11BlendState *b; ID3D11RasterizerState *r; float c[4] = {.1f, .2f, .3f, 1}, f[4] = {0, 0, 0, 1};
    OK(ID3D11Device_CreateBlendState(g->d, &bd, &b)); OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &r));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->msv, 0); ID3D11DeviceContext_ClearRenderTargetView(g->c, g->msv, c);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.2 + v.t.x * 0.6, 0.3 + v.t.y * 0.5, 0.7, (frac(v.t.x * 3 + v.t.y * 2) > 0.5 ? 1.0 : 0.0)); }", 0, 0);
    ID3D11DeviceContext_RSSetState(g->c, r); ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_ResolveSubresource(g->c, (ID3D11Resource *)g->rt, 0, (ID3D11Resource *)g->ms, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
}
static void s_masks(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.8, 0.5, 0.2, 0.25); }", 0, 0);
    for (int k = 0; k < 4; k++) {
        D3D11_BLEND_DESC d = {0, 0, {{0, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 1u << k}}};
        ID3D11BlendState *b; D3D11_VIEWPORT v = {k * 64.f, 0, 64, 256, 0, 1}; float f[4] = {0, 0, 0, 1};
        OK(ID3D11Device_CreateBlendState(g->d, &d, &b)); if (bad) return;
        ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u); ID3D11DeviceContext_RSSetViewports(g->c, 1, &v);
        ID3D11DeviceContext_Draw(g->c, 3, 0);
    }
}
static void s_frontback(G *g) {
    static const Vtx v[12] = {
        {-1, -1, .5f, ~0u}, {0, -1, .5f, ~0u}, {-1, 1, .5f, ~0u},
        {0, -1, .5f, ~0u}, {0, 1, .5f, ~0u}, {-1, 1, .5f, ~0u},
        {0, -1, .5f, ~0u}, {0, 1, .5f, ~0u}, {1, -1, .5f, ~0u},
        {0, 1, .5f, ~0u}, {1, 1, .5f, ~0u}, {1, -1, .5f, ~0u}};
    D3D11_DEPTH_STENCIL_DESC wd = {0, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_ALWAYS, 1, 255, 255,
        {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_INCR, D3D11_COMPARISON_ALWAYS},
        {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_DECR, D3D11_COMPARISON_ALWAYS}};
    D3D11_DEPTH_STENCIL_DESC td = {0, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_ALWAYS, 1, 255, 255,
        {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL},
        {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL}};
    D3D11_BLEND_DESC md = {0, 0, {{0, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 0}}};
    ID3D11DepthStencilState *ws, *ts; ID3D11BlendState *mb;
    ID3D11Buffer *b = buffer(g, D3D11_BIND_VERTEX_BUFFER, v, sizeof v, 0, 0, 0);
    if (bad) return;
    OK(ID3D11Device_CreateDepthStencilState(g->d, &wd, &ws));
    OK(ID3D11Device_CreateDepthStencilState(g->d, &td, &ts));
    OK(ID3D11Device_CreateBlendState(g->d, &md, &mb));
    if (bad) return;
    UINT stride = sizeof(Vtx), offset = 0; float f[4] = {0};
    ID3D11DeviceContext_ClearDepthStencilView(g->c, g->dsv, D3D11_CLEAR_STENCIL, 0, 1);
    state(g, COLOR, vl, 2); both_sides(g);
    ID3D11DeviceContext_IASetVertexBuffers(g->c, 0, 1, &b, &stride, &offset);
    ID3D11DeviceContext_OMSetBlendState(g->c, mb, f, ~0u);
    ID3D11DeviceContext_OMSetDepthStencilState(g->c, ws, 0);
    ID3D11DeviceContext_Draw(g->c, 12, 0);
    ID3D11DeviceContext_OMSetBlendState(g->c, 0, f, ~0u);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.9, 0.2, 0.1, 1); }", 0, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(g->c, ts, 2);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.1, 0.8, 0.3, 1); }", 0, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(g->c, ts, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_clamp(G *g) {
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 0, 0, 0, 0};
    D3D11_DEPTH_STENCIL_DESC dd = {0, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_ALWAYS};
    ID3D11RasterizerState *r; ID3D11DepthStencilState *d; D3D11_VIEWPORT v = {0, 0, 128, 256, 0, 1};
    OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &r)); OK(ID3D11Device_CreateDepthStencilState(g->d, &dd, &d));
    if (bad) return;
    ID3D11DeviceContext_RSSetState(g->c, r); ID3D11DeviceContext_OMSetDepthStencilState(g->c, d, 0); ID3D11DeviceContext_RSSetViewports(g->c, 1, &v);
    state(g, "struct V { float4 p : SV_Position; float2 t : T; };\nV vs(uint i : SV_VertexID) { V o; o.t = float2(i & 1, i >> 1) * 2; o.p = float4(o.t * float2(2, -2) + float2(-1, 1), -2, 1); return o; }\nfloat4 ps(V v) : SV_Target { return float4(v.t.x, v.t.y, 0.6, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    v.TopLeftX = 128; ID3D11DeviceContext_RSSetViewports(g->c, 1, &v);
    state(g, "struct V { float4 p : SV_Position; float2 t : T; };\nV vs(uint i : SV_VertexID) { V o; o.t = float2(i & 1, i >> 1) * 2; o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 4, 1); return o; }\nfloat4 ps(V v) : SV_Target { return float4(0.8 - v.t.x, v.t.y, 0.4, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_wire(G *g) {
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_WIREFRAME, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 0, 0};
    ID3D11RasterizerState *r;
    OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &r)); if (bad) return;
    state(g, COLOR, vl, 2); tris(g, 100); ID3D11DeviceContext_RSSetState(g->c, r); ID3D11DeviceContext_Draw(g->c, 300, 0);
}
static void s_linelist(G *g) {
    state(g, COLOR, vl, 2); tris(g, 80);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_LINELIST); ID3D11DeviceContext_Draw(g->c, 160, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP); ID3D11DeviceContext_Draw(g->c, 80, 160);
}
static void s_strip_cut(G *g) {
    USHORT ix[61];
    for (int i = 0; i < 30; i++) ix[i] = i, ix[31 + i] = 40 + i;
    ix[30] = 0xffff;
    ID3D11Buffer *b = buffer(g, D3D11_BIND_INDEX_BUFFER, ix, sizeof ix, 0, 0, 0);
    if (bad) return;
    state(g, COLOR, vl, 2); tris(g, 60); both_sides(g);
    ID3D11DeviceContext_IASetIndexBuffer(g->c, b, DXGI_FORMAT_R16_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_DrawIndexed(g->c, 61, 0, 0);
}
static void s_basevertex(G *g) {
    USHORT ix[180];
    for (int i = 0; i < 180; i++) ix[i] = i + 30;
    ID3D11Buffer *b = buffer(g, D3D11_BIND_INDEX_BUFFER, ix, sizeof ix, 0, 0, 0);
    if (bad) return;
    state(g, COLOR, vl, 2); tris(g, 60); both_sides(g);
    ID3D11DeviceContext_IASetIndexBuffer(g->c, b, DXGI_FORMAT_R16_UINT, 0);
    ID3D11DeviceContext_DrawIndexed(g->c, 180, 0, -30);
}
static void s_predicate(G *g) {
    D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION_PREDICATE, 0};
    ID3D11Predicate *qt = 0, *qf = 0;
    OK(ID3D11Device_CreatePredicate(g->d, &qd, &qt)); OK(ID3D11Device_CreatePredicate(g->d, &qd, &qf));
    if (bad) return;
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(1, 1, 1, 1); }", 0, 0);
    ID3D11DeviceContext_Begin(g->c, (ID3D11Asynchronous *)qt); ID3D11DeviceContext_Draw(g->c, 3, 0); ID3D11DeviceContext_End(g->c, (ID3D11Asynchronous *)qt);
    ID3D11DeviceContext_Begin(g->c, (ID3D11Asynchronous *)qf); ID3D11DeviceContext_End(g->c, (ID3D11Asynchronous *)qf);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.8, 0.3 + v.t.y * 0.4, 0.2, 1); }", 0, 0);
    ID3D11DeviceContext_SetPredication(g->c, qt, 1); ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_SetPredication(g->c, 0, 0);
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.1, 0.9, 0.1, 1); }", 0, 0);
    ID3D11DeviceContext_SetPredication(g->c, qf, 1); ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_SetPredication(g->c, 0, 0);
}
static void s_discard(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { if (frac(v.t.x * 5) > 0.35 && frac(v.t.y * 5) > 0.35) discard; return float4(v.t, 0.85, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_depth_out(G *g) {
    state(g, FULL "float4 ps(V v, out float d : SV_Depth) : SV_Target { d = 0.1 + 0.8 * frac(v.t.x * 2 + v.t.y * 2); return float4(0.9, 0.2, 0.1, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    D3D11_DEPTH_STENCIL_DESC d = {1, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_LESS};
    ID3D11DepthStencilState *s;
    OK(ID3D11Device_CreateDepthStencilState(g->d, &d, &s)); if (bad) return;
    state(g, FULL "float4 ps(V v) : SV_Target { return float4(0.1, 0.8, 0.3, 1); }", 0, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(g->c, s, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_frontface(G *g) {
    state(g, "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(float3 p : P, float4 c : C) { V o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v, bool f : SV_IsFrontFace) : SV_Target { return f ? float4(0.2, 0.8, 0.3, 1) : float4(0.8, 0.2, 0.4, 1); }", vl, 2);
    tris(g, 60); both_sides(g); ID3D11DeviceContext_Draw(g->c, 180, 0);
}
static void s_primid(G *g) {
    state(g, "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(float3 p : P, float4 c : C) { V o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v, uint id : SV_PrimitiveID) : SV_Target { return float4(frac(id * 0.17), frac(id * 0.31), frac(id * 0.53), 1); }", vl, 2);
    tris(g, 60); both_sides(g); ID3D11DeviceContext_Draw(g->c, 180, 0);
}
static void s_sampleindex(G *g) {
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 1, 0};
    ID3D11RasterizerState *rs; float c[4] = {.1f, .2f, .3f, 1};
    OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &rs)); if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->msv, 0); ID3D11DeviceContext_ClearRenderTargetView(g->c, g->msv, c);
    state(g, FULL "float4 ps(V v, uint s : SV_SampleIndex) : SV_Target { return float4(0.1 + v.t.x * 0.5 + s * 0.1, 0.1 + v.t.y * 0.5, 0.2 + s * 0.2, 1); }", 0, 0);
    ID3D11DeviceContext_RSSetState(g->c, rs); ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_ResolveSubresource(g->c, (ID3D11Resource *)g->rt, 0, (ID3D11Resource *)g->ms, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
}
static void s_indexable(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { float4 a[4]; a[0] = float4(0.8, 0.2, 0.2, 1); a[1] = float4(0.2, 0.8, 0.3, 1); a[2] = float4(0.3, 0.3, 0.9, 1); a[3] = float4(0.9, 0.7, 0.1, 1); uint i = ((uint)v.p.x / 8 + (uint)v.p.y / 8) & 3; return a[i]; }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_loops(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { float3 c = 0; int row = (int)(v.p.x / 64); for (int y = 0; y < 3; y++) { for (int x = 0; x < 3; x++) { switch ((x + y * 2 + row) & 3) { case 0: c += float3(0.12, 0.03, 0.01); break; case 1: c += float3(0.02, 0.11, 0.04); break; case 2: c += float3(0.01, 0.03, 0.10); break; default: c += float3(0.06, 0.07, 0.05); break; } } } return float4(c + float3(v.t.y * 0.1, v.t.x * 0.1, 0), 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_offset(G *g) {
    textured(g, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 512, noise, D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, "float4 ps(V v) : SV_Target { float2 u = v.t * 2.3 - 0.65; return v.p.x > 128 ? t.Sample(s, u, int2(2, -1)) : t.Sample(s, u, int2(-1, 3)); }");
}
static void s_samplebias(G *g) {
    textured(g, DXGI_FORMAT_R8G8B8A8_UNORM, 8, 512, smooth, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, "float4 ps(V v) : SV_Target { return t.SampleBias(s, v.t * 2.3 - 0.65, v.p.x > 128 ? 1.5 : -1.5); }");
}
static void s_gathercmp(G *g) {
    static float dep[128 * 128];
    for (int i = 0; i < 128 * 128; i++) dep[i] = (rnd() & 1023) / 1023.f;
    ID3D11ShaderResourceView *v = 0;
    tex(g, DXGI_FORMAT_R32_FLOAT, 128, 128, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE, 0, dep, 512, &v);
    if (bad) return;
    state(g, FULL "Texture2D t : register(t0); SamplerComparisonState s : register(s0); float4 ps(V v) : SV_Target { float2 u = v.t * 2.3 - 0.65; return v.p.x > 128 ? t.GatherCmp(s, u + 0.001, 0.5, int2(2, -1)) : t.GatherCmp(s, u + 0.001, 0.5, int2(-1, 1)); }", 0, 0);
    sampler(g, 0, D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_COMPARISON_LESS_EQUAL);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_msload(G *g) {
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 128, 128, 1, 1, 4, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, 0);
    if (bad) return;
    ID3D11RenderTargetView *r = 0; ID3D11ShaderResourceView *v = 0;
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 1, 0};
    ID3D11RasterizerState *rs; float c[4] = {.1f, .2f, .3f, 1};
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_SRV_DIMENSION_TEXTURE2DMS};
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)t, 0, &r));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, &sd, &v));
    OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &rs));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &r, 0); ID3D11DeviceContext_ClearRenderTargetView(g->c, r, c);
    ID3D11DeviceContext_RSSetState(g->c, rs);
    state(g, FULL "float4 ps(V v, uint s : SV_SampleIndex) : SV_Target { return float4(v.t.x + s * 0.1, v.t.y, 0.2 + s * 0.15, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, 0);
    state(g, FULL "Texture2DMS<float4> t : register(t0); float4 ps(V v) : SV_Target { int2 p = int2(v.p.xy / 2); uint w, h, n; t.GetDimensions(w, h, n); float4 c = 0; for (uint i = 0; i < n; i++) c += t.Load(p, i); return float4(c.rgb / (float)n, n / 4.0); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_centroid(G *g) {
    D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 1, 0};
    ID3D11RasterizerState *rs; float c[4] = {.1f, .2f, .3f, 1};
    OK(ID3D11Device_CreateRasterizerState(g->d, &rd, &rs)); if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->msv, 0); ID3D11DeviceContext_ClearRenderTargetView(g->c, g->msv, c);
    state(g, "struct O { float4 p : SV_Position; float4 c : C; };\nstruct V { float4 p : SV_Position; centroid float4 c : C; };\nO vs(float3 p : P, float4 c : C) { O o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v) : SV_Target { return v.c; }", vl, 2);
    tris(g, 60); ID3D11DeviceContext_RSSetState(g->c, rs); ID3D11DeviceContext_Draw(g->c, 180, 0);
    ID3D11DeviceContext_ResolveSubresource(g->c, (ID3D11Resource *)g->rt, 0, (ID3D11Resource *)g->ms, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
}
static void s_nointerp(G *g) {
    state(g, "struct O { float4 p : SV_Position; float4 c : C; };\nstruct V { float4 p : SV_Position; nointerpolation float4 c : C; };\nO vs(float3 p : P, float4 c : C) { O o; o.p = float4(p, 1); o.c = c; return o; }\nfloat4 ps(V v) : SV_Target { return v.c; }", vl, 2);
    tris(g, 60); both_sides(g); ID3D11DeviceContext_Draw(g->c, 180, 0);
}
static void s_cbuffers8(G *g) {
    static float k[8][4];
    ID3D11Buffer *b[8];
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 4; j++) k[i][j] = (rnd() & 255) / 255.f;
        b[i] = buffer(g, D3D11_BIND_CONSTANT_BUFFER, k[i], sizeof k[i], 0, 0, 0);
        if (bad) return;
    }
    state(g, "cbuffer C0 : register(b0) { float4 c0; }; cbuffer C1 : register(b1) { float4 c1; }; cbuffer C2 : register(b2) { float4 c2; }; cbuffer C3 : register(b3) { float4 c3; }; cbuffer C4 : register(b4) { float4 c4; }; cbuffer C5 : register(b5) { float4 c5; }; cbuffer C6 : register(b6) { float4 c6; }; cbuffer C7 : register(b7) { float4 c7; };\n" FULL "float4 ps(V v) : SV_Target { return (c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7) * 0.125 + float4(v.t * 0.05, 0, 0); }", 0, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g->c, 0, 8, b); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_clip(G *g) {
    state(g, "struct V { float4 p : SV_Position; float2 t : T; };\nstruct O { float4 p : SV_Position; float2 t : T; float clip : SV_ClipDistance; };\nO vs(uint i : SV_VertexID) { O o; o.t = float2(i & 1, i >> 1) * 2; o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 0.5, 1); o.clip = o.t.x + o.t.y - 0.6; return o; }\nfloat4 ps(V v) : SV_Target { return float4(v.t, 0.7, 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_intdiv(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { uint2 p = (uint2)v.p.xy; uint a = p.x + 17, b = (p.y % 23) + 3, c = (p.x * 7 + p.y) % 251; uint q = a / b, r = a % b, q2 = c / (b + 1), r2 = c % (b + 1); int ia = (int)p.x - 128, ib = (int)(p.y % 31) - 15; ib = ib | 1; int iq = ia / ib, ir = ia % ib; return float4((q + r) & 255, (q2 ^ r2) & 255, (iq ^ ir) & 255, 255) / 255.0; }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_f16(G *g) {
    state(g, FULL "float4 ps(V v) : SV_Target { uint2 p = (uint2)v.p.xy; uint h0 = ((p.x * 131u + p.y * 17u) & 0x3bffu) | ((p.x & 1u) << 15); uint h1 = ((p.x * 47u + p.y * 211u) & 0x3fffu) | ((p.y & 1u) << 15); uint h2 = ((p.x * 91u + p.y * 53u) & 0x43ffu) | (((p.x ^ p.y) & 1u) << 15); return float4(saturate(f16tof32(h0) * 0.25 + 0.5), saturate(f16tof32(h1) * 0.25 + 0.5), saturate(f16tof32(h2) * 0.125 + 0.5), 1); }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_atomics(G *g) {
    ID3D11Buffer *a = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 4 * 16, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    if (bad) return;
    ID3D11UnorderedAccessView *u = 0; ID3D11ShaderResourceView *v = 0; ID3D11ComputeShader *cs = 0;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER};
    ud.Buffer.NumElements = 4;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)a, &ud, &u));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)a, 0, &v));
    if (bad) return;
    ID3DBlob *c = hlsl("groupshared uint sum; groupshared uint bits;\nRWStructuredBuffer<uint4> o : register(u0);\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID, uint i : SV_GroupIndex, uint3 gi : SV_GroupID) { if (i == 0) { sum = 0; bits = 0; } GroupMemoryBarrierWithGroupSync(); uint q = p.x * 3 + p.y * 7 + 1; InterlockedAdd(sum, q); InterlockedOr(bits, 1u << (q & 31)); GroupMemoryBarrierWithGroupSync(); if (i == 0) o[gi.x + gi.y * 2] = uint4(sum, bits, 1, 1); }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 2, 2, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &none, 0);
    state(g, FULL "StructuredBuffer<uint4> b : register(t0); float4 ps(V v) : SV_Target { uint2 q = ((uint2)v.p.xy / 128) & 1; uint4 r = b[q.x + q.y * 2]; return float4((r.x & 255) / 255.0, (r.y & 255) / 255.0, (((r.x >> 8) ^ r.y) & 255) / 255.0, 1) + float4(v.t * 0.1, 0, 0); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_append(G *g) {
    ID3D11Buffer *a = buffer(g, D3D11_BIND_UNORDERED_ACCESS, 0, 64 * 16, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    ID3D11Buffer *o = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 16 * 16, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    if (bad) return;
    ID3D11UnorderedAccessView *u[2] = {0}; ID3D11ShaderResourceView *v = 0; ID3D11ComputeShader *ca = 0, *cc = 0;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ad = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER};
    ad.Buffer.NumElements = 64, ad.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
    D3D11_UNORDERED_ACCESS_VIEW_DESC od = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER};
    od.Buffer.NumElements = 16;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)a, &ad, &u[0]));
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)o, &od, &u[1]));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)o, 0, &v));
    if (bad) return;
    ID3DBlob *b1 = hlsl("AppendStructuredBuffer<float4> a : register(u0);\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID) { if (p.x + p.y < 9) a.Append(float4(p.x, p.y, p.x + p.y, 1)); }", "cs", "cs_5_0");
    ID3DBlob *b2 = hlsl("ConsumeStructuredBuffer<float4> c : register(u0); RWStructuredBuffer<float4> o : register(u1);\n[numthreads(1, 1, 1)] void cs(uint3 p : SV_DispatchThreadID) { float4 s = 0; for (int i = 0; i < 43; i++) s += c.Consume(); o[0] = s; }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(b1), ID3D10Blob_GetBufferSize(b1), 0, &ca));
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), 0, &cc));
    if (bad) return;
    UINT zero[4] = {0}; ID3D11UnorderedAccessView *none[2] = {0};
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g->c, u[0], zero);
    ID3D11DeviceContext_CSSetShader(g->c, ca, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u[0], 0);
    ID3D11DeviceContext_Dispatch(g->c, 1, 1, 1);
    ID3D11DeviceContext_CSSetShader(g->c, cc, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, none, 0);
    state(g, FULL "StructuredBuffer<float4> b : register(t0); float4 ps(V v) : SV_Target { float4 s = b[0]; return float4(s.x / 255.0, s.y / 255.0, s.z / 255.0, 1) + float4(v.t * 0.05, 0, 0); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_counter(G *g) {
    ID3D11Buffer *a = buffer(g, D3D11_BIND_UNORDERED_ACCESS, 0, 64 * 4, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    ID3D11Buffer *n = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 16, 0, 0, 0);
    if (bad) return;
    ID3D11UnorderedAccessView *u = 0; ID3D11ShaderResourceView *v = 0; ID3D11ComputeShader *cs = 0;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER};
    ud.Buffer.NumElements = 64, ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_COUNTER;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)a, &ud, &u));
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {DXGI_FORMAT_R32_UINT, D3D11_SRV_DIMENSION_BUFFER};
    sd.Buffer.NumElements = 4;
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)n, &sd, &v));
    if (bad) return;
    ID3DBlob *c = hlsl("RWStructuredBuffer<uint> b : register(u0);\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID) { if (p.x + p.y < 9) { b.IncrementCounter(); b[p.x + p.y * 8] = p.x + p.y; } }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    UINT zero[4] = {0}; ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(g->c, u, zero);
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &none, 0);
    ID3D11DeviceContext_CopyStructureCount(g->c, n, 0, u);
    state(g, FULL "Buffer<uint> b : register(t0); float4 ps(V v) : SV_Target { uint n = b.Load(0); return float4((n & 255) / 255.0, (n >> 8) / 255.0, v.t.x, 1); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_typed(G *g) {
    ID3D11Buffer *ub = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 64 * 4, 0, 0, 0);
    ID3D11Buffer *fb = buffer(g, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 64 * 4, 0, 0, 0);
    if (bad) return;
    ID3D11UnorderedAccessView *u[2] = {0}; ID3D11ShaderResourceView *v[2] = {0}; ID3D11ComputeShader *cs = 0;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_R32_UINT, D3D11_UAV_DIMENSION_BUFFER};
    D3D11_UNORDERED_ACCESS_VIEW_DESC fd = {DXGI_FORMAT_R32_FLOAT, D3D11_UAV_DIMENSION_BUFFER};
    D3D11_SHADER_RESOURCE_VIEW_DESC us = {DXGI_FORMAT_R32_UINT, D3D11_SRV_DIMENSION_BUFFER};
    D3D11_SHADER_RESOURCE_VIEW_DESC fs = {DXGI_FORMAT_R32_FLOAT, D3D11_SRV_DIMENSION_BUFFER};
    ud.Buffer.NumElements = fd.Buffer.NumElements = 64;
    us.Buffer.NumElements = fs.Buffer.NumElements = 64;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)ub, &ud, &u[0]));
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)fb, &fd, &u[1]));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)ub, &us, &v[0]));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)fb, &fs, &v[1]));
    if (bad) return;
    ID3DBlob *c = hlsl("RWBuffer<uint> u : register(u0); RWBuffer<float> f : register(u1);\n[numthreads(8, 8, 1)] void cs(uint3 p : SV_DispatchThreadID) { uint i = p.x + p.y * 8; u[i] = ((p.x * 37u + p.y * 101u) * 2654435761u) >> 16; f[i] = 0.2 + (p.x + p.y * 2) * 0.01; }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    ID3D11UnorderedAccessView *none[2] = {0};
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 2, none, 0);
    state(g, FULL "Buffer<uint> u : register(t0); Buffer<float> f : register(t1); float4 ps(V v) : SV_Target { uint2 q = (uint2)v.p.xy / 4; uint i = (q.x & 7) + (q.y & 7) * 8; uint x = u.Load(i); return float4((x & 255) / 255.0, ((x >> 8) & 255) / 255.0, f.Load(i), 1); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 2, v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_volume(G *g) {
    D3D11_TEXTURE3D_DESC d = {16, 16, 8, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture3D *t = 0; ID3D11UnorderedAccessView *u = 0; ID3D11ShaderResourceView *v = 0; ID3D11ComputeShader *cs = 0;
    OK(ID3D11Device_CreateTexture3D(g->d, &d, 0, &t)); if (bad) return;
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_UAV_DIMENSION_TEXTURE3D};
    ud.Texture3D.WSize = 8;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)t, &ud, &u));
    OK(ID3D11Device_CreateShaderResourceView(g->d, (ID3D11Resource *)t, 0, &v));
    if (bad) return;
    ID3DBlob *c = hlsl("RWTexture3D<unorm float4> t : register(u0);\n[numthreads(4, 4, 4)] void cs(uint3 p : SV_DispatchThreadID) { t[p] = float4(p.x / 15.0, p.y / 15.0, p.z / 7.0, 1); }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u, 0);
    ID3D11DeviceContext_Dispatch(g->c, 4, 4, 2);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &none, 0);
    state(g, FULL "Texture3D t : register(t0); float4 ps(V v) : SV_Target { uint2 q = (uint2)v.p.xy / 16; uint z = (q.x + q.y) & 7; return t.Load(int4(q, z, 0)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_cs_indirect(G *g) {
    UINT args[3] = {8, 8, 1};
    ID3D11Buffer *b = buffer(g, 0, args, sizeof args, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0);
    if (bad) return;
    ID3D11ShaderResourceView *v = 0; ID3D11UnorderedAccessView *u = 0; ID3D11ComputeShader *cs = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 1, 1, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, &v);
    if (bad) return;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)t, 0, &u));
    if (bad) return;
    ID3DBlob *c = hlsl("RWTexture2D<unorm float4> t : register(u0);\n[numthreads(4, 4, 1)] void cs(uint3 p : SV_DispatchThreadID) { t[p.xy] = float4(p.x / 31.0, p.y / 31.0, 0.6, 1); }", "cs", "cs_5_0");
    if (bad) return;
    OK(ID3D11Device_CreateComputeShader(g->d, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), 0, &cs)); if (bad) return;
    ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_CSSetShader(g->c, cs, 0, 0); ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &u, 0);
    ID3D11DeviceContext_DispatchIndirect(g->c, b, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g->c, 0, 1, &none, 0);
    state(g, FULL "Texture2D t : register(t0); float4 ps(V v) : SV_Target { return t.Load(int3(v.p.xy / 8, 0)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void s_ps_uav(G *g) {
    ID3D11ShaderResourceView *v = 0; ID3D11UnorderedAccessView *u = 0;
    ID3D11Texture2D *t = tex(g, DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1, 1, 1, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, &v);
    if (bad) return;
    OK(ID3D11Device_CreateUnorderedAccessView(g->d, (ID3D11Resource *)t, 0, &u));
    if (bad) return;
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g->c, 1, &g->rtv, g->dsv, 1, 1, &u, 0);
    state(g, FULL "RWTexture2D<unorm float4> u : register(u1); float4 ps(V v) : SV_Target { float4 c = float4(v.t.x, v.t.y, 0.7, 1); u[int2(v.p.xy)] = float4(1 - c.r, 1 - c.g, c.b, 1); return c; }", 0, 0);
    ID3D11DeviceContext_Draw(g->c, 3, 0);
    ID3D11UnorderedAccessView *none = 0;
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(g->c, 1, &g->rtv, g->dsv, 1, 1, &none, 0);
    state(g, FULL "Texture2D t : register(t0); float4 ps(V v) : SV_Target { return t.Load(int3(v.p.xy, 0)); }", 0, 0);
    ID3D11DeviceContext_PSSetShaderResources(g->c, 0, 1, &v); ID3D11DeviceContext_Draw(g->c, 3, 0);
}
static void add(G *g) { // sums a hundredth of each layer, so that none can be left out
    D3D11_BLEND_DESC d = {0, 0, {{1, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15}}};
    ID3D11BlendState *b; float f[4] = {.01f, .01f, .01f, 1};
    OK(ID3D11Device_CreateBlendState(g->d, &d, &b)); ID3D11DeviceContext_OMSetBlendState(g->c, b, f, ~0u);
}
// Work for a speed test: 20,000 draws of small triangles, then 400 layers of a heavy shader.
static void s_many(G *g) { state(g, COLOR, vl, 2); tris(g, 900); for (int i = 0; i < 20000; i++) ID3D11DeviceContext_Draw(g->c, 3, (i % 900) * 3); }
static void s_heavy(G *g) { state(g, FULL "float4 ps(V v) : SV_Target { float4 z = 0, c = v.t.xyyx; for (int i = 0; i < 400; i++) z = z.yzwx * 0.5 + c * c + z * z * 0.1 - 0.2; return frac(z); }", 0, 0); add(g); for (int i = 0; i < 100; i++) ID3D11DeviceContext_Draw(g->c, 3, 0); }

static const struct { const char *name; void (*f)(G *); int tolerance; } all[] = {
#define S(n, t) {#n, s_##n, t}
    S(triangles, 2), S(cull, 2), S(depth, 2), S(stencil, 2), S(bias, 2), S(alpha, 3), S(blend2, 3), S(blend3, 2), S(point, 1), S(linear, 3), S(mirror, 4), S(border, 1), S(white, 1), S(srgb, 1), S(load, 1), S(gather, 1), S(level, 5), S(bc1, 3), S(bc3, 3), S(bc5, 2), S(bc7, 1),
    S(r16, 1), S(a8, 1), S(565, 1), S(cb_offset, 1), S(clearview, 2), S(1010102, 1), S(math, 3), S(integer, 0), S(constants, 1), S(instances, 2), S(lines, 2), S(mips, 3), S(copies, 0), S(cube, 1), S(volume, 3), S(shadow, 2), S(compute, 0), S(msaa, 8), S(targets, 2), S(indirect, 2), S(queries, 0), S(geometry, 2), S(gs_cut, 2), S(gs_strip, 2), S(gs_lines, 2), S(gs_adjacent, 2), S(gs_instances, 2), S(tessellation, 3), S(ts_odd, 3), S(ts_even, 3), S(ts_quad, 3), S(rt_r8, 2), S(rt_r8g8, 2), S(rt_r16f, 2), S(rt_r16g16f, 2), S(rt_r16g16, 2), S(rt_r32f, 2), S(rt_r32g32f, 2), S(rt_r11g11b10, 3), S(rt_r16g16b16a16, 2), S(rt_snorm, 2), S(rt_bgr_srgb, 3), S(rt_srgb, 3), S(bc2, 3), S(bc4, 2), S(bc6h, 3), S(bc1_mips, 2), S(array, 1), S(cubearray, 1), S(tex1d, 1), S(tex1darray, 1), S(subviews, 1), S(typeless, 1), S(buf_f4, 1), S(buf_u8, 1), S(buf_u16, 0), S(rt_mip, 1), S(rt_layer, 1), S(rt_slice3d, 1), S(bc1_box, 3), S(map_pieces, 2), S(copy_buffer, 0), S(append, 0), S(mrt_blend, 2), S(dual, 2), S(a2c, 8), S(masks, 1), S(frontback, 2), S(clamp, 1), S(wire, 3), S(linelist, 2), S(strip_cut, 2), S(basevertex, 2), S(predicate, 1), S(discard, 1), S(depth_out, 2), S(frontface, 2), S(primid, 1), S(sampleindex, 8), S(indexable, 1), S(loops, 2), S(offset, 1), S(samplebias, 8), S(gathercmp, 1), S(msload, 8), S(centroid, 8), S(nointerp, 2), S(cbuffers8, 2), S(clip, 1), S(intdiv, 0), S(f16, 1), S(cs_atomics, 1), S(cs_append, 1), S(cs_counter, 1), S(cs_typed, 1), S(cs_volume, 1), S(cs_indirect, 1), S(ps_uav, 1), S(many, 3), S(heavy, 3),
};
enum { n_compared = sizeof all / sizeof *all - 2 };
static UINT pic[2][W * H], cost[2];
static UINT off(UINT a, UINT b) { // the largest difference of a channel
    UINT d = 0;
    for (int k = 0; k < 32; k += 8) { int x = (int)(a >> k & 255) - (int)(b >> k & 255); if (x < 0) x = -x; if ((UINT)x > d) d = x; }
    return d;
}
static int make(G *g, int hw) {
    HRESULT (WINAPI *create)(void *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **) = (void *)GetProcAddress(LoadLibraryA("d3d11.dll"), "D3D11CreateDevice");
    D3D_FEATURE_LEVEL l = 0;
    scene = hw ? "driver" : "warp";
    OK(create(0, hw ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, 0, 0, 0, 0, D3D11_SDK_VERSION, &g->d, &l, &g->c));
    g->hw = hw;
    print("%s: level %x, %d bits", scene, l, (int)sizeof(void *) * 8);
    if (bad) return 0;
    g->rt = tex(g, 28, W, H, 1, 1, 1, 0x20, 0, 0, 0, 0), g->ms = tex(g, 28, W, H, 1, 1, 4, 0x20, 0, 0, 0, 0), g->ds = tex(g, 45, W, H, 1, 1, 1, 0x40, 0, 0, 0, 0);
    OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)g->rt, 0, &g->rtv)); OK(ID3D11Device_CreateRenderTargetView(g->d, (ID3D11Resource *)g->ms, 0, &g->msv)); OK(ID3D11Device_CreateDepthStencilView(g->d, (ID3D11Resource *)g->ds, 0, &g->dsv));
    return !bad;
}
static void draw(G *g, int i) {
    float c[4] = {.1f, .2f, .3f, 1}; D3D11_VIEWPORT v = {0, 0, W, H, 0, 1}; D3D11_MAPPED_SUBRESOURCE m; LARGE_INTEGER a, b, f;
    D3D11_TEXTURE2D_DESC d = {W, H, 1, 1, 28, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ}; ID3D11Texture2D *s = 0;
    border = 0, scene = all[i].name, bad = 0, seed = 1234 + i;
    ID3D11DeviceContext_ClearState(g->c); ID3D11DeviceContext_RSSetViewports(g->c, 1, &v); ID3D11DeviceContext_OMSetRenderTargets(g->c, 1, &g->rtv, g->dsv);
    ID3D11DeviceContext_ClearRenderTargetView(g->c, g->rtv, c); ID3D11DeviceContext_ClearDepthStencilView(g->c, g->dsv, 3, 1, 1);
    memset(pic[g->hw], 0, sizeof pic[0]);
    OK(ID3D11Device_CreateTexture2D(g->d, &d, 0, &s));
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
    if (!bad) all[i].f(g);
    if (!s) return;
    if (i >= n_compared) { // a speed test: once more, now that its shaders are ready
        ID3D11DeviceContext_CopyResource(g->c, (ID3D11Resource *)s, (ID3D11Resource *)g->rt);
        OK(ID3D11DeviceContext_Map(g->c, (ID3D11Resource *)s, 0, D3D11_MAP_READ, 0, &m));
        if (bad) return;
        ID3D11DeviceContext_Unmap(g->c, (ID3D11Resource *)s, 0);
        seed = 1234 + i;
        QueryPerformanceCounter(&a);
        all[i].f(g);
    }
    ID3D11DeviceContext_CopyResource(g->c, (ID3D11Resource *)s, (ID3D11Resource *)g->rt);
    OK(ID3D11DeviceContext_Map(g->c, (ID3D11Resource *)s, 0, D3D11_MAP_READ, 0, &m));
    QueryPerformanceCounter(&b);
    cost[g->hw] = (int)((double)(b.QuadPart - a.QuadPart) * 1e6 / (double)f.QuadPart);
    if (!bad) {
        for (int y = 0; y < H; y++) memcpy(&pic[g->hw][y * W], (char *)m.pData + y * m.RowPitch, W * 4);
        ID3D11DeviceContext_Unmap(g->c, (ID3D11Resource *)s, 0);
    }
    HRESULT r = ID3D11Device_GetDeviceRemovedReason(g->d);
    if (r < 0) print("%s: the device is gone, %x", scene, r);
}
static void save(int i, int k) { // the picture, as hexadecimal runs on the wire are slow: raw on COM1
    char h[64]; DWORD w;
    int n = wsprintfA(h, "@@PIC %s-%c %d\r\n", all[i].name, k ? 'h' : 'w', W * H * 4);
    WriteFile(out, h, n, &w, 0); WriteFile(out, pic[k], W * H * 4, &w, 0); WriteFile(out, "\r\n", 2, &w, 0);
}
void start(void) {
    static G g[2];
    int good = 0, skipped = 0, n = sizeof all / sizeof *all;
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    compile = (void *)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    seed = 99;
    for (int i = 0; i < 1 << 16; i++) noise[i] = rnd() | rnd() << 24, smooth[i] = (i & 127) * 2 | ((i >> 7) & 127) * 2 << 8 | ((i * 3) & 255) / 2 << 16 | 0xff000000 - ((i & 63) << 24);
    if (make(&g[0], 0) && make(&g[1], 1))
        for (int i = 0; i < n; i++) {
            HRESULT e;
            skip = 0;
            dumping = all[i].name[1] == 's' || all[i].f == s_geometry || all[i].f == s_tessellation;
            draw(&g[0], i), e = bad, dumping = 0, draw(&g[1], i);
            if (skip) { print("skip %s: not offered", all[i].name); skipped++; continue; }
            // An edge that falls a hair to the other side is no error: such a pixel matches one beside it. "Wrong" ones match none.
            UINT diff = 0, wrong = 0, most = 0, at = 0, drawn = 0, t = all[i].tolerance;
            for (int p = 0; p < W * H; p++) {
                UINT d = off(pic[0][p], pic[1][p]);
                drawn += off(pic[0][p], pic[0][0]) > t || off(pic[0][p], 0xff4c331a) > 1;
                if (d > most) most = d;
                if (d <= t) continue;
                diff++;
                int close = 0;
                for (int y = p / W - 1; y <= p / W + 1; y++)
                    for (int x = p % W - 1; x <= p % W + 1; x++)
                        if (x >= 0 && y >= 0 && x < W && y < H && off(pic[0][y * W + x], pic[1][p]) <= t) close = 1;
                if (!close && !wrong++) at = p;
            }
            int ok = !e && !bad && drawn > 500 && wrong <= 8 && diff <= W * H / 200;
            good += ok;
            print("%s %s: %d pixels drawn, %d on an edge differ, %d wrong (first %d,%d: %x, %x), by %d at most; warp %d us, driver %d us", ok ? "ok  " : "BAD ", all[i].name, drawn, diff - wrong, wrong, at % W, at / W, pic[0][at], pic[1][at], most, cost[0], cost[1]);
            if (!ok) save(i, 0), save(i, 1);
        }
    print("%d of %d scenes agree, %d skipped", good, n, skipped);
    print("d3dend");
    ExitProcess(0);
}
