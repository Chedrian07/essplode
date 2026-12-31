// SPDX-License-Identifier: GPL-3.0-only
// A depth buffer copied into a colour texture, as Unity does for _CameraDepthTexture. Prints to COM1.
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
int _fltused;
#pragma function(memcpy, memset)
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory"); return r; }
void *memset(void *d, int v, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory"); return r; }
static HANDLE out;
static void print(const char *f, ...) {
    char b[600]; va_list a; __builtin_va_start(a, f); b[0] = b[1] = '@';
    int n = 2 + wvsprintfA(b + 2, f, a); b[n++] = '\r', b[n++] = '\n'; DWORD w; WriteFile(out, b, n, &w, 0);
}
static const char src[] =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, .5, 1); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { return t.Sample(s, float2(.5, .5)); }\n";
static ID3D11Device *d; static ID3D11DeviceContext *x;
static u_int read32(ID3D11Texture2D *src, DXGI_FORMAT f) {
    D3D11_TEXTURE2D_DESC td = {4, 4, 1, 1, f, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11Texture2D *st; ID3D11Device_CreateTexture2D(d, &td, 0, &st);
    ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)st, (ID3D11Resource *)src);
    D3D11_MAPPED_SUBRESOURCE m; u_int v = 0xdeadbeef;
    if (ID3D11DeviceContext_Map(x, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m) >= 0) v = *(u_int *)m.pData, ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)st, 0);
    return v;
}
static void zs(const char *who, DXGI_FORMAT f, int n) {
    D3D11_TEXTURE2D_DESC td = {5, 3, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    ID3D11Texture2D *t = 0, *a = 0, *b = 0; ID3D11DepthStencilView *v = 0; D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Device_CreateTexture2D(d, &td, 0, &t); ID3D11Device_CreateDepthStencilView(d, (ID3D11Resource *)t, 0, &v);
    td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateTexture2D(d, &td, 0, &a); ID3D11Device_CreateTexture2D(d, &td, 0, &b);
    if (!t || !v || !a || !b) { print("dcopy: %s format %d: no textures", who, f); return; }
    u_int got[2] = {0, 0}; int same = 0;
    ID3D11DeviceContext_ClearDepthStencilView(x, v, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, .5f, 0x5a);
    ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)a, (ID3D11Resource *)t);
    if (ID3D11DeviceContext_Map(x, (ID3D11Resource *)a, 0, D3D11_MAP_READ, 0, &m) >= 0) {
        u_int *p = (u_int *)((char *)m.pData + 2 * m.RowPitch + 4 * n); got[0] = p[0], got[1] = n == 8 ? p[1] & 255 : 0; ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)a, 0);
    }
    #define TEXEL(i) (n == 4 ? (i) * 1198372u | (i) * 17u << 24 : (0x3f000000u + (i) * 99991u))
    if (ID3D11DeviceContext_Map(x, (ID3D11Resource *)a, 0, D3D11_MAP_WRITE, 0, &m) >= 0) {
        for (u_int i = 0; i < 15; i++) { u_int *p = (u_int *)((char *)m.pData + i / 5 * m.RowPitch + i % 5 * n); p[0] = TEXEL(i); if (n == 8) p[1] = i * 17; }
        ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)a, 0);
    }
    ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)t, (ID3D11Resource *)a); ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)b, (ID3D11Resource *)t);
    if (ID3D11DeviceContext_Map(x, (ID3D11Resource *)b, 0, D3D11_MAP_READ, 0, &m) >= 0) {
        for (u_int i = 0; i < 15; i++) { u_int *p = (u_int *)((char *)m.pData + i / 5 * m.RowPitch + i % 5 * n); same += p[0] == TEXEL(i) && (n == 4 || (p[1] & 255) == i * 17); }
        ID3D11DeviceContext_Unmap(x, (ID3D11Resource *)b, 0);
    }
    print("dcopy: %s format %d: clear reads %x %x, %d of 15 texels survive", who, f, got[0], got[1], same);
}
void start(void) {
    out = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    HRESULT (WINAPI *compile)(const void *, SIZE_T, const char *, const D3D_SHADER_MACRO *, ID3DInclude *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **) =
        (void *)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    HRESULT (WINAPI *create)(void *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **) =
        (void *)GetProcAddress(LoadLibraryA("d3d11.dll"), "D3D11CreateDevice");
    D3D_FEATURE_LEVEL fl, want = D3D_FEATURE_LEVEL_11_0;
    if (create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, &want, 1, D3D11_SDK_VERSION, &d, &fl, &x) < 0) { print("dcopy: no device"); ExitProcess(1); }
    // 1: depth (R32_TYPELESS as D32_FLOAT) cleared to 0.25, copied into R32_FLOAT, read back
    D3D11_TEXTURE2D_DESC td = {4, 4, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *dt, *ct; ID3D11DepthStencilView *dv;
    ID3D11Device_CreateTexture2D(d, &td, 0, &dt);
    D3D11_DEPTH_STENCIL_VIEW_DESC dvd = {DXGI_FORMAT_D32_FLOAT, D3D11_DSV_DIMENSION_TEXTURE2D};
    ID3D11Device_CreateDepthStencilView(d, (ID3D11Resource *)dt, &dvd, &dv);
    td.Format = DXGI_FORMAT_R32_FLOAT, td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(d, &td, 0, &ct);
    ID3D11DeviceContext_ClearDepthStencilView(x, dv, D3D11_CLEAR_DEPTH, .25f, 0);
    ID3D11DeviceContext_CopyResource(x, (ID3D11Resource *)ct, (ID3D11Resource *)dt);
    u_int v = read32(ct, DXGI_FORMAT_R32_FLOAT);
    print("dcopy: depth into R32_FLOAT %s (%x)", v == 0x3e800000 ? "right" : "WRONG", v);
    // 2: depth with stencil. A clear read back, then texels written from memory and read back, on this device and on Windows' own (WARP)
    for (int k = 0; k < 2; k++) {
        if (k && create(0, D3D_DRIVER_TYPE_WARP, 0, 0, &want, 1, D3D11_SDK_VERSION, &d, &fl, &x) < 0) break;
        zs(k ? "WARP" : "ours", DXGI_FORMAT_D24_UNORM_S8_UINT, 4), zs(k ? "WARP" : "ours", DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 8);
    }
    print("dcopy: done");
    ExitProcess(0);
}
