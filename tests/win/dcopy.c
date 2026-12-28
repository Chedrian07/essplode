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
    ExitProcess(0);
}
